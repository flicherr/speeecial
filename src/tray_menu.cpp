#include "tray_menu.hpp"
#include "win_util.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <commctrl.h>
#include <cstdlib>
#include <exception>
#include <oleacc.h>
#include <random>
#include <shellscalingapi.h>
#include <vector>

namespace snow
{
namespace
{
template <class T> struct Gdi {
	T value{};

	~Gdi()
	{
		if (value) {
			DeleteObject(value);
		}
	}

	Gdi() = default;
	Gdi(const Gdi &) = delete;
	Gdi &operator=(const Gdi &) = delete;
};

struct MenuHandle {
	HMENU value{};

	~MenuHandle()
	{
		if (value) {
			DestroyMenu(value);
		}
	}
};

struct IconHandle {
	HICON value{};

	~IconHandle()
	{
		if (value) {
			DestroyIcon(value);
		}
	}
};

struct ScreenDC {
	HDC value = GetDC(nullptr);

	~ScreenDC()
	{
		if (value) {
			ReleaseDC(nullptr, value);
		}
	}
};

struct SavedDC {
	HDC dc;
	int state;

	explicit SavedDC(HDC value) : dc(value), state(SaveDC(value)) {}

	~SavedDC()
	{
		if (state) {
			RestoreDC(dc, state);
		}
	}
};
enum class Role { item, header, section, separator };

struct Entry {
	MSAAMENUINFO accessibility{}; // Must be first, with no virtual table.
	std::wstring label, value, spoken;
	HMENU owner{}, child{};
	MenuGlyph glyph{};
	MenuMark mark{};
	Role role{};
	UINT width{}, height{};
	UINT id{};
	UINT menu_position{};
	int minimum{}, maximum{}, position{};
	std::function<void(int)> changed;
	std::vector<std::wstring> values;
	int value_width = 0;
	bool is_new = false;
	int badge_width = 0, badge_height = 0;

	std::wstring slider_value(int slider_position) const
	{
		return values.empty() ? std::to_wstring(slider_position) + L" px"
		                      : values[static_cast<std::size_t>(
									slider_position - minimum)];
	}
};

struct Palette {
	COLORREF background, text, muted, accent, hover, active, line, track, thumb,
		texture, badge_background, badge_text, badge_border;
};

Palette palette(bool dark) noexcept
{
	if (dark) {
		return {RGB(23, 27, 31),    RGB(232, 241, 247), RGB(150, 174, 188),
		        RGB(143, 210, 243), RGB(35, 62, 82),    RGB(29, 43, 54),
		        RGB(88, 116, 134),  RGB(65, 85, 99),    RGB(235, 246, 252),
		        RGB(26, 31, 36),    RGB(68, 51, 26),    RGB(255, 208, 123),
		        RGB(158, 119, 54)};
	}
	return {RGB(247, 250, 252), RGB(34, 48, 58),    RGB(91, 116, 132),
	        RGB(65, 149, 197),  RGB(218, 238, 249), RGB(233, 244, 250),
	        RGB(125, 158, 178), RGB(187, 208, 221), RGB(255, 255, 255),
	        RGB(240, 246, 250), RGB(255, 240, 207), RGB(110, 69, 0),
	        RGB(184, 121, 21)};
}

bool native_accessibility() noexcept
{
	HIGHCONTRASTW contrast{sizeof(contrast)};
	BOOL reader = FALSE;
	SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(contrast), &contrast, 0);
	SystemParametersInfoW(SPI_GETSCREENREADER, 0, &reader, 0);
	return (contrast.dwFlags & HCF_HIGHCONTRASTON) || reader;
}

bool dark_preference() noexcept
{
	DWORD light = 1, bytes = sizeof(light);
	RegGetValueW(
		HKEY_CURRENT_USER,
		L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
		L"AppsUseLightTheme", RRF_RT_REG_DWORD, nullptr, &light, &bytes);
	return light == 0;
}

wchar_t lower(wchar_t c) noexcept
{
	CharLowerBuffW(&c, 1);
	return c;
}
}

struct TrayMenu::Impl {
	// Destruction is in reverse order: menus disappear before data/brush/fonts.
	std::vector<std::unique_ptr<Entry>> entries;
	// Windows SDK RPC headers define small as a macro; use an explicit font
	// name.
	Gdi<HFONT> body, title, small_font, badge_font;
	Gdi<HBITMAP> texture;
	Gdi<HBRUSH> background;
	IconHandle icon;
	MenuHandle root;
	Palette colors{};
	UINT dpi = 96;
	int width_limit = 1000, height_limit = 1000, body_height = 13;
	bool custom = true;

	int px(int dip) const noexcept
	{
		return MulDiv(dip, static_cast<int>(dpi), 96);
	}

	Impl(HINSTANCE instance, POINT anchor, MenuTheme theme)
	{
		const auto monitor = MonitorFromPoint(anchor, MONITOR_DEFAULTTONEAREST);
		UINT dx = 96, dy = 96;
		if (SUCCEEDED(GetDpiForMonitor(monitor, MDT_EFFECTIVE_DPI, &dx, &dy))) {
			dpi = dx;
		}
		MONITORINFO bounds{sizeof(bounds)};
		if (GetMonitorInfoW(monitor, &bounds)) {
			width_limit =
				std::max(px(120), static_cast<int>(bounds.rcWork.right -
			                                       bounds.rcWork.left) -
			                          px(16));
			height_limit =
				std::max(px(80), static_cast<int>(bounds.rcWork.bottom -
			                                      bounds.rcWork.top) -
			                         px(12));
		}
		custom = theme != MenuTheme::native && !native_accessibility();
		colors = palette(theme == MenuTheme::dark ||
		                 (theme == MenuTheme::automatic && dark_preference()));
		root.value = CreatePopupMenu();
		check_win(root.value != nullptr, "Create tray menu");
		if (!custom) {
			configure(root.value);
			return;
		}
		NONCLIENTMETRICSW metrics{sizeof(metrics)};
		LOGFONTW font{};
		if (SystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS, sizeof(metrics),
		                               &metrics, 0, dpi)) {
			font = metrics.lfMenuFont;
		} else {
			wcscpy_s(font.lfFaceName, L"Segoe UI");
		}
		font.lfHeight =
			-std::max(px(13), std::abs(static_cast<int>(font.lfHeight)));
		font.lfWeight = FW_NORMAL;
		font.lfQuality = CLEARTYPE_QUALITY;
		body.value = CreateFontIndirectW(&font);
		font.lfHeight = -std::max(
			px(11), std::abs(static_cast<int>(font.lfHeight)) - px(1));
		small_font.value = CreateFontIndirectW(&font);
		font.lfHeight = -std::max(
			px(15),
			std::abs(static_cast<int>(metrics.lfMenuFont.lfHeight)) + px(2));
		font.lfWeight = FW_SEMIBOLD;
		title.value = CreateFontIndirectW(&font);
		font.lfHeight = -px(11);
		badge_font.value = CreateFontIndirectW(&font);
		// Cache a stable noise tile so repainting never changes the pattern.
		constexpr int cells_per_side = 32;
		const int texture_side = px(cells_per_side * 4);
		BITMAPINFO tile{};
		tile.bmiHeader = {sizeof(BITMAPINFOHEADER),
		                  texture_side,
		                  -texture_side,
		                  1,
		                  32,
		                  BI_RGB,
		                  0,
		                  0,
		                  0,
		                  0,
		                  0};
		void *pixels = nullptr;
		texture.value = CreateDIBSection(nullptr, &tile, DIB_RGB_COLORS,
		                                 &pixels, nullptr, 0);
		if (texture.value && pixels) {
			std::array<DWORD, 4> shades{};
			for (int i = 0; i < 4; ++i) {
				const auto channel = [i](BYTE from, BYTE to) {
					return static_cast<DWORD>((from * (3 - i) + to * i) / 3);
				};
				shades[i] = (channel(GetRValue(colors.background),
				                     GetRValue(colors.texture))
				             << 16) |
				            (channel(GetGValue(colors.background),
				                     GetGValue(colors.texture))
				             << 8) |
				            channel(GetBValue(colors.background),
				                    GetBValue(colors.texture));
			}
			std::array<DWORD, cells_per_side * cells_per_side> cells{};
			std::minstd_rand random(0x5eed);
			for (auto &cell : cells) {
				cell = shades[random() % shades.size()];
			}
			for (int y = 0; y < texture_side; ++y) {
				const int row = y * cells_per_side / texture_side;
				for (int x = 0; x < texture_side; ++x) {
					const int column = x * cells_per_side / texture_side;
					static_cast<DWORD *>(pixels)[y * texture_side + x] =
						cells[row * cells_per_side + column];
				}
			}
			background.value = CreatePatternBrush(texture.value);
		}
		if (!background.value) {
			background.value = CreateSolidBrush(colors.background);
		}
		check_win(body.value && title.value && small_font.value &&
		              badge_font.value && background.value,
		          "Create tray menu resources");
		icon.value = static_cast<HICON>(LoadImageW(
			instance, MAKEINTRESOURCEW(101), IMAGE_ICON, px(20), px(20), 0));
		ScreenDC screen;
		check_win(screen.value != nullptr, "Measure tray font");
		SavedDC saved(screen.value);
		SelectObject(screen.value, body.value);
		TEXTMETRICW text{};
		if (GetTextMetricsW(screen.value, &text)) {
			body_height = text.tmHeight;
		}
		configure(root.value);
	}

	void configure(HMENU menu)
	{
		MENUINFO info{sizeof(info)};
		info.fMask = MIM_MAXHEIGHT;
		info.cyMax = static_cast<UINT>(height_limit);
		if (custom) {
			info.fMask |= MIM_BACKGROUND | MIM_STYLE;
			info.hbrBack = background.value;
			info.dwStyle = MNS_NOCHECK;
		}
		check_win(SetMenuInfo(menu, &info), "Configure tray menu");
	}

	Entry *find(ULONG_PTR data) const noexcept
	{
		for (const auto &e : entries) {
			if (reinterpret_cast<ULONG_PTR>(e.get()) == data) {
				return e.get();
			}
		}
		return nullptr;
	}

	struct Frame {
		HWND window{};
		HMENU menu{};
		HRGN original{}, outline{};
		int width{}, height{};
	};

	std::array<Frame, 32> frames{};
	inline static thread_local Impl *tracking = nullptr;
	bool attaching = false;
	Entry *dragging = nullptr;
	HWND drag_window{};
	HWND owner_window{};
	std::exception_ptr input_error;

	RECT slider_track(RECT row, const Entry &entry) const noexcept
	{
		return {row.left + px(12), row.bottom - px(16),
		        row.right - px(20) - entry.value_width, row.bottom - px(12)};
	}

	void change_slider(Entry &entry, int position, HWND window)
	{
		position = std::clamp(position, entry.minimum, entry.maximum);
		if (position == entry.position) {
			return;
		}
		entry.position = position;
		entry.value = entry.slider_value(position);
		entry.spoken = entry.label + L", " + entry.value;
		entry.accessibility.pszWText = entry.spoken.data();
		entry.accessibility.cchWText = static_cast<DWORD>(entry.spoken.size());
		if (entry.changed) {
			entry.changed(position);
		}
		InvalidateRect(window, nullptr, FALSE);
		UpdateWindow(window);
	}

	void drag_slider(Entry &entry, HWND window, POINT point)
	{
		RECT row{};
		if (!GetMenuItemRect(owner_window, entry.owner, entry.menu_position,
		                     &row)) {
			return;
		}
		const auto track = slider_track(row, entry);
		const float fraction =
			std::clamp(static_cast<float>(point.x - track.left) /
		                   std::max(1L, track.right - track.left),
		               0.0f, 1.0f);
		change_slider(entry,
		              entry.minimum +
		                  static_cast<int>(std::lround(
							  fraction * (entry.maximum - entry.minimum))),
		              window);
	}

	bool slider_input(const MSG &message)
	{
		// MSG.pt is in screen coordinates and belongs to this input event.
		const POINT point = message.pt;
		if (dragging && (message.message == WM_MOUSEMOVE ||
		                 message.message == WM_LBUTTONUP)) {
			drag_slider(*dragging, drag_window, point);
			if (message.message == WM_LBUTTONUP) {
				dragging = nullptr;
			}
			return true;
		}
		const bool mouse = message.message == WM_LBUTTONDOWN ||
		                   message.message == WM_LBUTTONDBLCLK;
		const bool keyboard = message.message == WM_KEYDOWN;
		if (!mouse && !keyboard) {
			return false;
		}
		for (const auto &f : frames) {
			MENUBARINFO menu{sizeof(menu)};
			if (!f.window || !IsWindowVisible(f.window) ||
			    !GetMenuBarInfo(f.window, OBJID_CLIENT, 0, &menu) ||
			    !owns(menu.hMenu)) {
				continue;
			}
			for (int i = 0; i < GetMenuItemCount(menu.hMenu); ++i) {
				MENUITEMINFOW item{sizeof(item)};
				item.fMask = MIIM_DATA | MIIM_STATE;
				RECT row{};
				if (!GetMenuItemInfoW(menu.hMenu, i, TRUE, &item) ||
				    !GetMenuItemRect(owner_window, menu.hMenu, i, &row)) {
					continue;
				}
				auto *entry = find(item.dwItemData);
				if (!entry || entry->mark != MenuMark::slider ||
				    (mouse ? !PtInRect(&row, point)
				           : !(item.fState & MFS_HILITE))) {
					continue;
				}
				if (mouse) {
					if (point.y < row.bottom - px(26)) {
						return true;
					}
					dragging = entry;
					drag_window = f.window;
					drag_slider(*entry, f.window, point);
					return true;
				}
				int next = entry->position;
				switch (message.wParam) {
				case VK_LEFT:
					--next;
					break;
				case VK_RIGHT:
					++next;
					break;
				case VK_HOME:
					next = entry->minimum;
					break;
				case VK_END:
					next = entry->maximum;
					break;
				case VK_RETURN:
				case VK_SPACE:
					return true;
				default:
					return false;
				}
				change_slider(*entry, next, f.window);
				return true;
			}
		}
		return false;
	}

	static LRESULT CALLBACK input_hook(int code, WPARAM wp, LPARAM lp) noexcept
	{
		if (code == MSGF_MENU && tracking) {
			try {
				if (tracking->slider_input(
						*reinterpret_cast<const MSG *>(lp))) {
					return 1;
				}
			} catch (...) {
				tracking->input_error = std::current_exception();
				EndMenu();
				return 1;
			}
		}
		return CallNextHookEx(nullptr, code, wp, lp);
	}

	bool owns(HMENU menu) const noexcept
	{
		return menu == root.value ||
		       std::any_of(entries.begin(), entries.end(), [&](const auto &e) {
				   return e->child == menu && menu;
			   });
	}

	Frame *frame(HWND window) noexcept
	{
		for (auto &f : frames) {
			if (f.window == window) {
				return &f;
			}
		}
		return nullptr;
	}

	void forget(Frame &f, bool restore) noexcept
	{
		if (restore && IsWindow(f.window)) {
			RemoveWindowSubclass(f.window, frame_proc,
			                     reinterpret_cast<UINT_PTR>(this));
			if (SetWindowRgn(f.window, f.original, FALSE)) {
				f.original = nullptr;
			}
		}
		if (f.original) {
			DeleteObject(f.original);
		}
		if (f.outline) {
			DeleteObject(f.outline);
		}
		f = {};
	}

	void shape(Frame &f) noexcept
	{
		RECT r{};
		if (!GetWindowRect(f.window, &r)) {
			return;
		}
		const int w = r.right - r.left, h = r.bottom - r.top,
				  q = std::max(1, px(3)), depth = std::max(1, px(4));
		if (w == f.width && h == f.height) {
			return;
		}
		if (w < 40 * q || h < 10 * q) {
			return;
		}
		const auto x = [w, q](int numerator, int denominator) {
			return w * numerator / denominator / q * q;
		};
		const POINT outline[]{{4 * q, 0},
		                      {w - 4 * q, 0},
		                      {w - 4 * q, q},
		                      {w - 3 * q, q},
		                      {w - 3 * q, 2 * q},
		                      {w - 2 * q, 2 * q},
		                      {w - 2 * q, 3 * q},
		                      {w - q, 3 * q},
		                      {w - q, 4 * q},
		                      {w, 4 * q},
		                      {w, h - 4 * q},
		                      {w - q, h - 4 * q},
		                      {w - q, h - 3 * q},
		                      {w - 2 * q, h - 3 * q},
		                      {w - 2 * q, h - 2 * q},
		                      {w - 3 * q, h - 2 * q},
		                      {w - 3 * q, h - q},
		                      {w - 4 * q, h - q},
		                      {w - 4 * q, h},
		                      {4 * q, h},
		                      {4 * q, h - q},
		                      {3 * q, h - q},
		                      {3 * q, h - 2 * q},
		                      {2 * q, h - 2 * q},
		                      {2 * q, h - 3 * q},
		                      {q, h - 3 * q},
		                      {q, h - 4 * q},
		                      {0, h - 4 * q},
		                      {0, 4 * q},
		                      {q, 4 * q},
		                      {q, 3 * q},
		                      {2 * q, 3 * q},
		                      {2 * q, 2 * q},
		                      {3 * q, 2 * q},
		                      {3 * q, q},
		                      {4 * q, q}};
		HRGN region = CreatePolygonRgn(
			outline, static_cast<int>(std::size(outline)), WINDING);
		Gdi<HRGN> cut;
		cut.value = CreateRectRgn(0, 0, 0, 0);
		if (!region || !cut.value) {
			if (region) {
				DeleteObject(region);
			}
			return;
		}
		const bool main = f.menu == root.value;
		const RECT main_cuts[]{{x(1, 7), 0, x(1, 5), depth},
		                       {x(1, 4), 0, x(1, 2), depth},
		                       {x(7, 10), 0, x(3, 4), depth},
		                       {x(1, 6), h - depth, x(1, 4), h},
		                       {x(3, 5), h - depth, x(2, 3), h},
		                       {x(5, 6), h - depth, x(9, 10), h}};
		const RECT submenu_cuts[]{{x(1, 6), 0, x(1, 4), depth},
		                          {x(2, 3), 0, x(3, 4), depth},
		                          {x(1, 4), h - depth, x(1, 3), h},
		                          {x(2, 3), h - depth, x(3, 4), h}};
		const auto *cuts = main ? main_cuts : submenu_cuts;
		const auto count =
			main ? std::size(main_cuts) : std::size(submenu_cuts);
		for (std::size_t i = 0; i < count; ++i) {
			const auto &recess = cuts[i];
			if (!SetRectRgn(cut.value, recess.left, recess.top, recess.right,
			                recess.bottom) ||
			    CombineRgn(region, region, cut.value, RGN_DIFF) == ERROR) {
				DeleteObject(region);
				return;
			}
		}
		HRGN copy = CreateRectRgn(0, 0, 0, 0);
		if (!region || !copy ||
		    CombineRgn(copy, region, nullptr, RGN_COPY) == ERROR) {
			if (region) {
				DeleteObject(region);
			}
			if (copy) {
				DeleteObject(copy);
			}
			return;
		}
		// SetWindowRgn sends position messages synchronously. Cache first.
		f.width = w;
		f.height = h;
		if (f.outline) {
			DeleteObject(f.outline);
		}
		f.outline = copy;
		if (!SetWindowRgn(f.window, region, TRUE)) {
			DeleteObject(region);
			DeleteObject(f.outline);
			f.outline = nullptr;
			f.width = f.height = 0;
		}
	}

	void paint_frame(Frame &f) noexcept
	{
		if (!f.outline) {
			return;
		}
		HDC dc = GetWindowDC(f.window);
		if (!dc) {
			return;
		}
		{
			SavedDC saved(dc);
			RECT window{}, client{};
			GetWindowRect(f.window, &window);
			GetClientRect(f.window, &client);
			MapWindowPoints(f.window, nullptr,
			                reinterpret_cast<POINT *>(&client), 2);
			OffsetRect(&client, -window.left, -window.top);
			const RECT bounds{0, 0, f.width, f.height};
			const int clip = SaveDC(dc);
			ExcludeClipRect(dc, client.left, client.top, client.right,
			                client.bottom);
			FillRect(dc, &bounds, background.value);
			if (clip) {
				RestoreDC(dc, clip);
			}
			SetDCBrushColor(dc, colors.line);
			FrameRgn(dc, f.outline,
			         static_cast<HBRUSH>(GetStockObject(DC_BRUSH)),
			         std::max(1, px(1)), std::max(1, px(1)));
			// USER32 may paint native arrows with a different theme. Repaint
			// only their reserved gutter; retain native submenu hit
			// testing/navigation.
			MENUBARINFO menu{sizeof(menu)};
			if (GetMenuBarInfo(f.window, OBJID_CLIENT, 0, &menu) &&
			    owns(menu.hMenu)) {
				for (int i = 0; i < GetMenuItemCount(menu.hMenu); ++i) {
					MENUITEMINFOW info{sizeof(info)};
					info.fMask = MIIM_SUBMENU | MIIM_STATE | MIIM_DATA;
					RECT row{};
					if (!GetMenuItemInfoW(menu.hMenu, static_cast<UINT>(i),
					                      TRUE, &info) ||
					    !GetMenuItemRect(nullptr, menu.hMenu,
					                     static_cast<UINT>(i), &row)) {
						continue;
					}
					OffsetRect(&row, -window.left, -window.top);
					if (row.top < client.top || row.bottom > client.bottom) {
						continue; // Leave USER32's scrolling arrows
						          // unobstructed.
					}
					if (const auto *entry = find(info.dwItemData);
					    entry && entry->role == Role::header) {
						SetDCBrushColor(dc, colors.line);
						const RECT divider{0, row.bottom - std::max(1, px(1)),
						                   f.width, row.bottom};
						FillRect(dc, &divider,
						         static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
					}
					if (!info.hSubMenu) {
						continue;
					}
					const int cy = (row.top + row.bottom) / 2,
							  x = row.right - px(14);
					RECT gutter{x - px(1), cy - px(6), row.right - px(5),
					            cy + px(7)};
					SetDCBrushColor(dc, colors.hover);
					FillRect(dc, &gutter,
					         (info.fState & MFS_HILITE)
					             ? static_cast<HBRUSH>(GetStockObject(DC_BRUSH))
					             : background.value);
					SetDCBrushColor(dc, (info.fState & MFS_HILITE)
					                        ? colors.accent
					                        : colors.muted);
					for (int n = 0; n < 4; ++n) {
						RECT upper{x + px(n), cy - px(3 - n), x + px(n + 1),
						           cy - px(2 - n)};
						RECT lower{x + px(n), cy + px(3 - n), x + px(n + 1),
						           cy + px(4 - n)};
						FillRect(dc, &upper,
						         static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
						FillRect(dc, &lower,
						         static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
					}
				}
			}
		}
		ReleaseDC(f.window, dc);
	}

	void paint_item_frame(const DRAWITEMSTRUCT &item,
	                      const Entry &entry) const noexcept
	{
		for (const auto &f : frames) {
			if (!f.window || f.menu != entry.owner || !f.outline) {
				continue;
			}
			RECT window{}, row{};
			if (!GetWindowRect(f.window, &window) ||
			    !GetMenuItemRect(nullptr, entry.owner, entry.menu_position,
			                     &row)) {
				return;
			}
			Gdi<HRGN> outline;
			outline.value = CreateRectRgn(0, 0, 0, 0);
			if (!outline.value || CombineRgn(outline.value, f.outline, nullptr,
			                                 RGN_COPY) == ERROR) {
				return;
			}
			OffsetRgn(outline.value,
			          item.rcItem.left - (row.left - window.left),
			          item.rcItem.top - (row.top - window.top));
			SetDCBrushColor(item.hDC, colors.line);
			FrameRgn(item.hDC, outline.value,
			         static_cast<HBRUSH>(GetStockObject(DC_BRUSH)),
			         std::max(1, px(1)), std::max(1, px(1)));
			return;
		}
	}

	static LRESULT CALLBACK frame_proc(HWND window, UINT message, WPARAM wp,
	                                   LPARAM lp, UINT_PTR id,
	                                   DWORD_PTR data) noexcept
	{
		auto &self = *reinterpret_cast<Impl *>(data);
		if (message == WM_NCDESTROY) {
			RemoveWindowSubclass(window, frame_proc, id);
			if (auto *f = self.frame(window)) {
				self.forget(*f, false);
			}
			return DefSubclassProc(window, message, wp, lp);
		}
		const auto result = DefSubclassProc(window, message, wp, lp);
		if (auto *f = self.frame(window)) {
			if (message == WM_WINDOWPOSCHANGED || message == WM_SHOWWINDOW ||
			    message == WM_PAINT || message == WM_NCPAINT ||
			    message == WM_MOUSEMOVE || message == WM_KEYDOWN) {
				self.shape(*f);
				self.paint_frame(*f);
			}
		}
		return result;
	}

	static LRESULT CALLBACK menu_hook(int code, WPARAM wp, LPARAM lp) noexcept
	{
		auto *self = tracking;
		if (code >= 0 && self && !self->attaching) {
			const auto &msg = *reinterpret_cast<const CWPSTRUCT *>(lp);
			if ((msg.message == WM_WINDOWPOSCHANGED ||
			     msg.message == WM_WINDOWPOSCHANGING ||
			     msg.message == WM_SHOWWINDOW || msg.message == WM_PAINT) &&
			    !self->frame(msg.hwnd)) {
				// Only our own HMENU tree, on the calling thread. Never style
				// Explorer.
				wchar_t name[32]{};
				GetClassNameW(msg.hwnd, name, 32);
				if (std::wcscmp(name, L"#32768") == 0) {
					self->attaching = true;
					MENUBARINFO menu{sizeof(menu)};
					if (GetMenuBarInfo(msg.hwnd, OBJID_CLIENT, 0, &menu) &&
					    self->owns(menu.hMenu)) {
						for (auto &f : self->frames) {
							if (f.window) {
								continue;
							}
							HRGN original = CreateRectRgn(0, 0, 0, 0);
							if (!original) {
								break;
							}
							if (GetWindowRgn(msg.hwnd, original) == ERROR) {
								DeleteObject(original);
								original = nullptr;
							}
							if (SetWindowSubclass(
									msg.hwnd, frame_proc,
									reinterpret_cast<UINT_PTR>(self),
									reinterpret_cast<DWORD_PTR>(self))) {
								f.window = msg.hwnd;
								f.menu = menu.hMenu;
								f.original = original;
							} else if (original) {
								DeleteObject(original);
							}
							break;
						}
					}
					self->attaching = false;
				}
			}
		}
		return CallNextHookEx(nullptr, code, wp, lp);
	}

	UINT track(UINT flags, POINT anchor, HWND owner)
	{
		if (!custom || tracking) {
			return static_cast<UINT>(TrackPopupMenuEx(
				root.value, flags, anchor.x, anchor.y, owner, nullptr));
		}

		struct Session {
			Impl &self;
			HHOOK hook{};
			HHOOK filter{};

			~Session()
			{
				if (filter) {
					UnhookWindowsHookEx(filter);
				}
				self.dragging = nullptr;
				self.drag_window = nullptr;
				self.owner_window = nullptr;
				if (hook) {
					UnhookWindowsHookEx(hook);
				}
				tracking = nullptr;
				for (auto &f : self.frames) {
					if (f.window) {
						self.forget(f, true);
					}
				}
			}
		} session{*this};

		tracking = this;
		owner_window = owner;
		input_error = nullptr;
		session.hook = SetWindowsHookExW(WH_CALLWNDPROC, menu_hook, nullptr,
		                                 GetCurrentThreadId());
		session.filter = SetWindowsHookExW(WH_MSGFILTER, input_hook, nullptr,
		                                   GetCurrentThreadId());
		check_win(session.hook && session.filter, "Initialize menu controls");
		const auto selected = static_cast<UINT>(TrackPopupMenuEx(
			root.value, flags, anchor.x, anchor.y, owner, nullptr));
		if (input_error) {
			std::rethrow_exception(input_error);
		}
		return selected;
	}

	void append(HMENU menu, UINT id, std::wstring label, Role role,
	            MenuGlyph glyph, MenuMark mark, bool checked,
	            std::wstring value = {}, HMENU child = nullptr,
	            bool enabled = true, bool is_new = false)
	{
		auto entry = std::make_unique<Entry>();
		auto &e = *entry;
		e.label = std::move(label);
		e.value = std::move(value);
		e.owner = menu;
		e.child = child;
		e.role = role;
		e.glyph = glyph;
		e.id = id;
		e.menu_position = static_cast<UINT>(GetMenuItemCount(menu));
		e.mark = mark;
		e.is_new = is_new;
		e.spoken = e.label + (is_new ? L", new" : L"") +
		           (e.value.empty() ? L"" : L", " + e.value);
		e.accessibility = {MSAA_MENU_SIG, static_cast<DWORD>(e.spoken.size()),
		                   e.spoken.data()};
		std::wstring native_text = e.label + (is_new ? L" [new]" : L"") +
		                           (e.value.empty() ? L"" : L"\t" + e.value);
		if (custom) {
			ScreenDC screen;
			check_win(screen.value != nullptr, "Measure tray menu");
			SavedDC saved(screen.value);
			SelectObject(
				screen.value,
				role == Role::header
					? title.value
					: (role == Role::section ? small_font.value : body.value));
			SIZE label_size{}, value_size{};
			GetTextExtentPoint32W(screen.value, e.label.c_str(),
			                      static_cast<int>(e.label.size()),
			                      &label_size);
			SelectObject(screen.value, small_font.value);
			GetTextExtentPoint32W(screen.value, e.value.c_str(),
			                      static_cast<int>(e.value.size()),
			                      &value_size);
			if (is_new) {
				SelectObject(screen.value, badge_font.value);
				SIZE badge_size{};
				GetTextExtentPoint32W(screen.value, L"new", 3, &badge_size);
				e.badge_width =
					std::max(px(34), static_cast<int>(badge_size.cx) + px(8));
				e.badge_height =
					std::max(px(16), static_cast<int>(badge_size.cy) + px(2));
			}
			// Match the actual text origin, control area and value gap in
			// draw().
			const int left_padding =
				role == Role::header ? 40 : (role == Role::item ? 38 : 12);
			const int right_padding =
				role == Role::item
					? (mark == MenuMark::toggle ? 46 : (child ? 26 : 12))
					: 12;
			const int value_gap = e.value.empty() ? 0 : 12;
			const int content_width =
				static_cast<int>(label_size.cx + value_size.cx) +
				px(left_padding + right_padding + value_gap) +
				(is_new ? px(8) + e.badge_width : 0);
			e.width = static_cast<UINT>(std::min(
				width_limit,
				std::max(px(menu == root.value ? 282 : 208), content_width)));
			e.height = static_cast<UINT>(
				role == Role::header ? std::max(px(36), body_height + px(10))
				: role == Role::section
					? std::max(px(32), static_cast<int>(label_size.cy) + px(18))
				: role == Role::separator
					? px(11)
					: std::max({px(26), body_height + px(8),
			                    e.badge_height + px(4)}));
		}
		MENUITEMINFOW info{sizeof(info)};
		info.fMask = MIIM_ID | MIIM_FTYPE | MIIM_STATE | MIIM_STRING;
		info.wID = id;
		info.fState = checked ? MFS_CHECKED : MFS_UNCHECKED;
		if (role != Role::item || !enabled) {
			info.fState |= MFS_DISABLED;
		}
		info.dwTypeData = native_text.data();
		info.fType = role == Role::separator ? MFT_SEPARATOR : MFT_STRING;
		if (mark == MenuMark::radio) {
			info.fType |= MFT_RADIOCHECK;
		}
		if (child) {
			info.fMask |= MIIM_SUBMENU;
			info.hSubMenu = child;
		}
		if (custom) {
			info.fMask |= MIIM_DATA;
			info.fType =
				MFT_OWNERDRAW | (mark == MenuMark::radio ? MFT_RADIOCHECK : 0);
			info.dwItemData = reinterpret_cast<ULONG_PTR>(entry.get());
		}
		// Store before InsertMenuItem: callbacks must always see stable item
		// data.
		entries.push_back(std::move(entry));
		check_win(InsertMenuItemW(menu,
		                          static_cast<UINT>(GetMenuItemCount(menu)),
		                          TRUE, &info),
		          "Add tray item");
	}

	void draw_badge(HDC dc, RECT bounds, bool disabled) const noexcept
	{
		SavedDC saved(dc);
		if (!saved.state) {
			return;
		}
		const int l = bounds.left, t = bounds.top, r = bounds.right,
				  b = bounds.bottom, q = px(2);
		const POINT outline[]{{l + q, t}, {r - q, t}, {r - q, t + q},
		                      {r, t + q}, {r, b - q}, {r - q, b - q},
		                      {r - q, b}, {l + q, b}, {l + q, b - q},
		                      {l, b - q}, {l, t + q}, {l + q, t + q}};
		Gdi<HRGN> region;
		region.value = CreatePolygonRgn(
			outline, static_cast<int>(std::size(outline)), WINDING);
		if (!region.value) {
			return;
		}
		const auto brush = static_cast<HBRUSH>(GetStockObject(DC_BRUSH));
		SetDCBrushColor(dc, disabled ? colors.active : colors.badge_background);
		FillRgn(dc, region.value, brush);
		SetDCBrushColor(dc, disabled ? colors.line : colors.badge_border);
		FrameRgn(dc, region.value, brush, std::max(1, px(1)),
		         std::max(1, px(1)));
		IntersectClipRect(dc, l + q, t + px(1), r - q, b - px(1));
		SelectObject(dc, badge_font.value);
		SetTextColor(dc, disabled ? colors.muted : colors.badge_text);
		RECT label{l + px(4), t, r - px(4), b};
		DrawTextW(dc, L"new", 3, &label,
		          DT_SINGLELINE | DT_CENTER | DT_VCENTER | DT_NOPREFIX);
	}

	void glyph(HDC dc, MenuGlyph kind, int x, int y) const noexcept
	{
		// Eight cells per side, each 2 DIP: coarse pixels in the same 16 DIP
		// slot.
		std::array<unsigned char, 8> pixels{};
		switch (kind) {
		case MenuGlyph::snow:
			pixels = {0b00010000, 0b01010100, 0b00111000, 0b11111110,
			          0b00111000, 0b01010100, 0b00010000, 0b00000000};
			break;
		case MenuGlyph::wind:
			pixels = {0b00000000, 0b00000110, 0b11111100, 0b00000000,
			          0b00111111, 0b00000000, 0b11111000, 0b00000000};
			break;
		case MenuGlyph::layers:
			pixels = {0b11111000, 0b10001000, 0b10001000, 0b10001110,
			          0b11111010, 0b00100010, 0b00111110, 0b00000000};
			break;
		case MenuGlyph::bank:
			pixels = {0b00000000, 0b00000000, 0b00100000, 0b01110000,
			          0b11110100, 0b11111110, 0b11111111, 0b00000000};
			break;
		case MenuGlyph::cursor:
			pixels = {0b10000000, 0b11000000, 0b11100000, 0b11110000,
			          0b11111000, 0b11100000, 0b10110000, 0b00011000};
			break;
		case MenuGlyph::speed:
			pixels = {0b00000000, 0b00000011, 0b00000011, 0b00011011,
			          0b00011011, 0b11011011, 0b11011011, 0b00000000};
			break;
		case MenuGlyph::capture:
			pixels = {0b11100111, 0b10000001, 0b10011001, 0b00100100,
			          0b00100100, 0b10011001, 0b10000001, 0b11100111};
			break;
		case MenuGlyph::startup:
			pixels = {0b00000000, 0b00011111, 0b00000011, 0b00000101,
			          0b00001001, 0b00010001, 0b00100000, 0b01000000};
			break;
		case MenuGlyph::tools:
			pixels = {0b11111111, 0b10000001, 0b10100001, 0b10010001,
			          0b10101101, 0b10000001, 0b11111111, 0b00000000};
			break;
		case MenuGlyph::pause:
			pixels = {0b00000000, 0b01100110, 0b01100110, 0b01100110,
			          0b01100110, 0b01100110, 0b01100110, 0b00000000};
			break;
		case MenuGlyph::stop:
			pixels = {0b00000000, 0b01111110, 0b01111110, 0b01111110,
			          0b01111110, 0b01111110, 0b01111110, 0b00000000};
			break;
		case MenuGlyph::exit:
			pixels = {0b01110000, 0b01000000, 0b01000100, 0b01000010,
			          0b01011111, 0b01000010, 0b01000100, 0b01110000};
			break;
		case MenuGlyph::clear:
			pixels = {0b00000001, 0b00000010, 0b00000100, 0b00001000,
			          0b00111000, 0b01001000, 0b11011000, 0b10101000};
			break;
		case MenuGlyph::folder:
			pixels = {0b01110000, 0b11111000, 0b10001111, 0b10000001,
			          0b10000001, 0b10000001, 0b11111111, 0b00000000};
			break;
		case MenuGlyph::file:
			pixels = {0b00111100, 0b00100110, 0b00100010, 0b00111010,
			          0b00100010, 0b00111010, 0b00100010, 0b00111110};
			break;
		case MenuGlyph::theme:
			pixels = {0b00111100, 0b01110010, 0b11110001, 0b11110001,
			          0b11110001, 0b11110001, 0b01110010, 0b00111100};
			break;
		case MenuGlyph::language:
			pixels = {0b00111100, 0b01011010, 0b10011001, 0b11111111,
			          0b10011001, 0b01011010, 0b00111100, 0b00000000};
			break;
		case MenuGlyph::refresh:
			pixels = {0b00111100, 0b01000010, 0b10000011, 0b10000111,
			          0b10000000, 0b01000010, 0b00111100, 0b00000000};
			break;
		case MenuGlyph::settings:
			pixels = {0b00100100, 0b01111110, 0b11011011, 0b01100110,
			          0b01100110, 0b11011011, 0b01111110, 0b00100100};
			break;
		case MenuGlyph::save:
			pixels = {0b11111110, 0b10111011, 0b10111001, 0b10000001,
			          0b10111101, 0b10100101, 0b10100101, 0b11111111};
			break;
		case MenuGlyph::load:
			pixels = {0b01110000, 0b11111000, 0b10001111, 0b10010001,
			          0b10111001, 0b10010001, 0b10000001, 0b11111111};
			break;
		case MenuGlyph::reset:
			pixels = {0b00011100, 0b00100010, 0b01000001, 0b10000010,
			          0b11000100, 0b01101000, 0b00110000, 0b00011111};
			break;
		default:
			return;
		}
		for (int row = 0; row < 8; ++row) {
			for (int column = 0; column < 8; ++column) {
				if ((pixels[row] & (0x80 >> column)) == 0) {
					continue;
				}
				RECT dot{x + px(column * 2), y + px(row * 2),
				         x + px((column + 1) * 2), y + px((row + 1) * 2)};
				FillRect(dc, &dot,
				         static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
			}
		}
	}
};

TrayMenu::TrayMenu(HINSTANCE instance, POINT anchor, MenuTheme theme)
	: impl_(std::make_unique<Impl>(instance, anchor, theme))
{
}

TrayMenu::~TrayMenu() = default;

HMENU TrayMenu::handle() const noexcept
{
	return impl_->root.value;
}

bool TrayMenu::styled() const noexcept
{
	return impl_->custom;
}

UINT TrayMenu::track(UINT flags, POINT anchor, HWND owner)
{
	return impl_->track(flags, anchor, owner);
}

void TrayMenu::header(const std::wstring &version)
{
	impl_->append(handle(), 0, L"speeecial", Role::header, MenuGlyph::none,
	              MenuMark::none, false, version);
}

void TrayMenu::section(HMENU menu, const std::wstring &label)
{
	impl_->append(menu, 0, label, Role::section, MenuGlyph::none,
	              MenuMark::none, false);
}

void TrayMenu::separator(HMENU menu)
{
	impl_->append(menu, 0, {}, Role::separator, MenuGlyph::none, MenuMark::none,
	              false);
}

HMENU TrayMenu::submenu(HMENU parent, const std::wstring &label,
                        MenuGlyph glyph, const std::wstring &value, bool is_new)
{
	MenuHandle child{CreatePopupMenu()};
	check_win(child.value != nullptr, "Create tray submenu");
	impl_->configure(child.value);
	impl_->append(parent, 0, label, Role::item, glyph, MenuMark::none, false,
	              value, child.value, true, is_new);
	const auto result = child.value;
	child.value = nullptr;
	return result;
}

void TrayMenu::item(HMENU menu, UINT id, const std::wstring &label,
                    MenuMark mark, bool checked, MenuGlyph glyph,
                    const std::wstring &value, bool enabled)
{
	impl_->append(menu, id, label, Role::item, glyph, mark, checked, value,
	              nullptr, enabled);
}

void TrayMenu::slider(HMENU menu, UINT id, const std::wstring &label,
                      int minimum, int maximum, int value,
                      std::function<void(int)> changed,
                      std::vector<std::wstring> values)
{
	check_win(maximum > minimum, "Invalid slider range");
	check_win(values.empty() || values.size() == static_cast<std::size_t>(
													 maximum - minimum + 1),
	          "Invalid slider labels");
	value = std::clamp(value, minimum, maximum);
	const auto formatted = [&](int position) {
		return values.empty()
		           ? std::to_wstring(position) + L" px"
		           : values[static_cast<std::size_t>(position - minimum)];
	};
	if (!impl_->custom) {
		const auto choices =
			submenu(menu, label, MenuGlyph::none, formatted(value));
		for (int position = minimum; position <= maximum; ++position) {
			item(choices, id + position, formatted(position), MenuMark::radio,
			     position == value);
		}
		return;
	}
	impl_->append(menu, id, label, Role::item, MenuGlyph::none,
	              MenuMark::slider, false, formatted(value));
	auto &entry = *impl_->entries.back();
	entry.minimum = minimum;
	entry.maximum = maximum;
	entry.position = value;
	entry.changed = std::move(changed);
	entry.values = std::move(values);
	entry.value_width = impl_->px(40);
	ScreenDC screen;
	check_win(screen.value != nullptr, "Measure slider values");
	SavedDC saved(screen.value);
	SelectObject(screen.value, impl_->body.value);
	for (int position = minimum; position <= maximum; ++position) {
		const auto text = entry.slider_value(position);
		SIZE extent{};
		check_win(GetTextExtentPoint32W(screen.value, text.c_str(),
		                                static_cast<int>(text.size()), &extent),
		          "Measure slider value");
		entry.value_width =
			std::max(entry.value_width, static_cast<int>(extent.cx));
	}
	entry.width = static_cast<UINT>(std::min(
		impl_->width_limit, std::max(static_cast<int>(entry.width),
	                                 impl_->px(128) + entry.value_width)));
	entry.height = static_cast<UINT>(
		std::max(impl_->px(52), impl_->body_height * 2 + impl_->px(16)));
}

bool TrayMenu::measure(MEASUREITEMSTRUCT &item) const noexcept
{
	const auto *entry = impl_->find(item.itemData);
	if (!impl_->custom || item.CtlType != ODT_MENU || !entry) {
		return false;
	}
	item.itemWidth = entry->width;
	item.itemHeight = entry->height;
	return true;
}

bool TrayMenu::draw(const DRAWITEMSTRUCT &item) const noexcept
{
	const auto *e = impl_->find(item.itemData);
	if (!impl_->custom || item.CtlType != ODT_MENU || !e || !item.hDC) {
		return false;
	}
	auto &s = *impl_;
	const auto px = [&](int n) { return s.px(n); };
	const auto &c = s.colors;
	const auto dc = item.hDC;
	SavedDC saved(dc);
	if (!saved.state) {
		return false;
	}
	IntersectClipRect(dc, item.rcItem.left, item.rcItem.top, item.rcItem.right,
	                  item.rcItem.bottom);

	// The recessed outline overlaps the first and last owner-drawn rows.
	// Restore it in the same DC after every row update, including selection.
	struct ItemFrame {
		const Impl &menu;
		const DRAWITEMSTRUCT &item;
		const Entry &entry;

		~ItemFrame()
		{
			menu.paint_item_frame(item, entry);
		}
	} frame{s, item, *e};
	FillRect(dc, &item.rcItem, s.background.value);
	SetBkMode(dc, TRANSPARENT);
	SelectObject(dc, GetStockObject(DC_BRUSH));
	SelectObject(dc, GetStockObject(NULL_PEN));
	const bool active = (item.itemState & ODS_CHECKED) != 0;
	const bool hot =
		(item.itemState & ODS_SELECTED) != 0 && e->role == Role::item;
	RECT r = item.rcItem;
	const int cy = (r.top + r.bottom) / 2;
	if (e->role == Role::separator) {
		SetDCBrushColor(dc, c.line);
		for (int x = r.left + px(12); x < r.right - px(12); x += px(5)) {
			RECT dot{x, cy, x + std::max(1, px(1)), cy + std::max(1, px(1))};
			FillRect(dc, &dot, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
		}
		return true;
	}
	if (e->mark == MenuMark::slider) {
		SelectObject(dc, s.body.value);
		SetTextColor(dc, hot ? c.accent : c.text);
		RECT label{r.left + px(12), r.top + px(4), r.right - px(12),
		           r.top + px(8) + s.body_height};
		DrawTextW(dc, e->label.c_str(), -1, &label,
		          DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS);
		const auto track = s.slider_track(r, *e);
		const int thumb =
			track.left +
			static_cast<int>(static_cast<long long>(track.right - track.left) *
		                     (e->position - e->minimum) /
		                     (e->maximum - e->minimum));
		for (int x = track.left; x < track.right; x += std::max(1, px(4))) {
			RECT cell{x, track.top,
			          std::min<LONG>(x + std::max(1, px(2)), track.right),
			          track.bottom};
			SetDCBrushColor(dc, x <= thumb ? c.muted : c.track);
			FillRect(dc, &cell, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
		}
		RECT handle{thumb - px(2), track.top - px(4), thumb + px(2),
		            track.bottom + px(4)};
		SetDCBrushColor(dc, c.text);
		FillRect(dc, &handle, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
		RECT value{track.right + px(8), r.bottom - px(24), r.right - px(12),
		           r.bottom - px(4)};
		SetTextColor(dc, c.muted);
		DrawTextW(dc, e->value.c_str(), -1, &value,
		          DT_SINGLELINE | DT_VCENTER | DT_RIGHT | DT_NOPREFIX);
		return true;
	}
	if (hot || (active && e->mark != MenuMark::toggle)) {
		SetDCBrushColor(dc, hot ? c.hover : c.active);
		const int l = r.left + px(4), t = r.top + px(2), rr = r.right - px(4),
				  b = r.bottom - px(2), q = px(2);
		const POINT outline[]{{l + q, t},  {rr - q, t}, {rr - q, t + q},
		                      {rr, t + q}, {rr, b - q}, {rr - q, b - q},
		                      {rr - q, b}, {l + q, b},  {l + q, b - q},
		                      {l, b - q},  {l, t + q},  {l + q, t + q}};
		Gdi<HRGN> region;
		region.value = CreatePolygonRgn(
			outline, static_cast<int>(std::size(outline)), WINDING);
		if (region.value) {
			FillRgn(dc, region.value,
			        static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
			SetDCBrushColor(dc, hot ? c.accent : c.line);
			FrameRgn(dc, region.value,
			         static_cast<HBRUSH>(GetStockObject(DC_BRUSH)),
			         std::max(1, px(1)), std::max(1, px(1)));
		}
	}
	if (e->role == Role::header) {
		if (s.icon.value) {
			DrawIconEx(dc, r.left + px(12), cy - px(10), s.icon.value, px(20),
			           px(20), 0, nullptr, DI_NORMAL);
		}
		SelectObject(dc, s.title.value);
		SetTextColor(dc, c.text);
		RECT text{r.left + px(40), r.top, r.right - px(70), r.bottom};
		DrawTextW(dc, e->label.c_str(), -1, &text,
		          DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS);
		SelectObject(dc, s.small_font.value);
		SetTextColor(dc, c.muted);
		SIZE name_size{};
		SelectObject(dc, s.title.value);
		GetTextExtentPoint32W(dc, e->label.c_str(),
		                      static_cast<int>(e->label.size()), &name_size);
		SelectObject(dc, s.small_font.value);
		text = {r.left + px(48) + name_size.cx, r.top, r.right - px(12),
		        r.bottom};
		DrawTextW(dc, e->value.c_str(), -1, &text,
		          DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);
		SetDCBrushColor(dc, c.line);
		const RECT divider{r.left, r.bottom - std::max(1, px(1)), r.right,
		                   r.bottom};
		FillRect(dc, &divider, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
		return true;
	}
	if (e->role == Role::section) {
		SelectObject(dc, s.small_font.value);
		SetTextColor(dc, c.muted);
		RECT text{r.left + px(12), r.top + px(10), r.right - px(12),
		          r.bottom - px(8)};
		DrawTextW(dc, e->label.c_str(), -1, &text,
		          DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS);
		return true;
	}
	const bool disabled = (item.itemState & (ODS_DISABLED | ODS_GRAYED)) != 0;
	const auto ink = disabled ? c.muted : (active ? c.accent : c.text);
	Gdi<HPEN> pen;
	pen.value = CreatePen(PS_SOLID, std::max(1, px(1)), ink);
	SelectObject(dc, pen.value ? pen.value : GetStockObject(DC_PEN));
	SetDCPenColor(dc, ink);
	SelectObject(dc, GetStockObject(NULL_BRUSH));
	SetDCBrushColor(dc, ink);
	s.glyph(dc, e->glyph, r.left + px(12), cy - px(8));
	if (e->mark == MenuMark::radio) {
		SelectObject(dc, GetStockObject(DC_BRUSH));
		SelectObject(dc, GetStockObject(NULL_PEN));
		SetDCBrushColor(dc, active ? c.accent : c.track);
		const int size = px(active ? 7 : 4);
		RECT mark{r.left + px(20) - size / 2, cy - size / 2,
		          r.left + px(20) + (size + 1) / 2, cy + (size + 1) / 2};
		FillRect(dc, &mark, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
	}
	if (e->mark == MenuMark::toggle) {
		SelectObject(dc, GetStockObject(DC_BRUSH));
		SelectObject(dc, GetStockObject(NULL_PEN));
		const int x = r.right - px(36);
		// Position AND colour encode the state; off must not look like on.
		for (int cell = 0; cell < 5; ++cell) {
			RECT block{x + px(cell * 5), cy - px(3), x + px(cell * 5 + 4),
			           cy + px(4)};
			SetDCBrushColor(dc, active ? c.accent : c.track);
			FillRect(dc, &block, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
		}
		const int thumb_x = x + px(active ? 19 : -1);
		RECT thumb{thumb_x, cy - px(5), thumb_x + px(10), cy + px(6)};
		SetDCBrushColor(dc, c.thumb);
		FillRect(dc, &thumb, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
		SetDCBrushColor(dc, active ? c.accent : c.muted);
		FrameRect(dc, &thumb, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
	}
	SelectObject(dc, s.body.value);
	SetTextColor(dc, ink);
	int right =
		r.right - px(e->mark == MenuMark::toggle ? 46 : (e->child ? 26 : 12));
	if (!e->value.empty()) {
		SelectObject(dc, s.small_font.value);
		SIZE extent{};
		GetTextExtentPoint32W(dc, e->value.c_str(),
		                      static_cast<int>(e->value.size()), &extent);
		RECT value{std::max(r.left + px(100), right - extent.cx), r.top, right,
		           r.bottom};
		SetTextColor(dc, active ? c.accent : c.muted);
		DrawTextW(dc, e->value.c_str(), -1, &value,
		          DT_SINGLELINE | DT_VCENTER | DT_RIGHT | DT_NOPREFIX |
		              DT_END_ELLIPSIS);
		right = value.left - px(12);
		SelectObject(dc, s.body.value);
		SetTextColor(dc, ink);
	}
	RECT text{r.left + px(38), r.top, right, r.bottom};
	RECT badge{};
	if (e->is_new && right - text.left >= e->badge_width + px(8)) {
		SIZE extent{};
		GetTextExtentPoint32W(dc, e->label.c_str(),
		                      static_cast<int>(e->label.size()), &extent);
		text.right = std::min<LONG>(right - e->badge_width - px(8),
		                            text.left + extent.cx);
		const int x = text.right + px(8), y = cy - e->badge_height / 2;
		badge = {x, y, x + e->badge_width, y + e->badge_height};
	}
	DrawTextW(dc, e->label.c_str(), -1, &text,
	          DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS);
	if (badge.right > badge.left) {
		s.draw_badge(dc, badge, disabled);
	}
	// USER32 owns the submenu arrow and its activation area.
	if ((item.itemState & ODS_FOCUS) && !(item.itemState & ODS_NOFOCUSRECT)) {
		RECT focus{r.left + px(5), r.top + px(2), r.right - px(5),
		           r.bottom - px(2)};
		DrawFocusRect(dc, &focus);
	}
	// Deselect the temporary pen before DeleteObject, then restore the caller
	// DC.
	SelectObject(dc, GetStockObject(DC_PEN));
	return true;
}

LRESULT TrayMenu::character(wchar_t key, HMENU menu) const noexcept
{
	key = lower(key);
	int current = -1, first = -1, next = -1;
	unsigned matches = 0;
	const int count = GetMenuItemCount(menu);
	for (int i = 0; i < count; ++i) {
		MENUITEMINFOW info{sizeof(info)};
		info.fMask = MIIM_DATA | MIIM_STATE;
		if (!GetMenuItemInfoW(menu, static_cast<UINT>(i), TRUE, &info)) {
			continue;
		}
		if (info.fState & MFS_HILITE) {
			current = i;
		}
	}
	for (int i = 0; i < count; ++i) {
		MENUITEMINFOW info{sizeof(info)};
		info.fMask = MIIM_DATA | MIIM_STATE;
		if (!GetMenuItemInfoW(menu, static_cast<UINT>(i), TRUE, &info) ||
		    (info.fState & MFS_DISABLED)) {
			continue;
		}
		const auto *e = impl_->find(info.dwItemData);
		if (!e || e->role != Role::item || e->label.empty() ||
		    lower(e->label.front()) != key) {
			continue;
		}
		++matches;
		if (first < 0) {
			first = i;
		}
		if (i > current && next < 0) {
			next = i;
		}
	}
	if (!matches) {
		return MAKELRESULT(0, MNC_IGNORE);
	}
	const int selected = next < 0 ? first : next;
	MENUITEMINFOW info{sizeof(info)};
	info.fMask = MIIM_DATA;
	GetMenuItemInfoW(menu, selected, TRUE, &info);
	const auto *entry = impl_->find(info.dwItemData);
	return MAKELRESULT(selected,
	                   matches == 1 && entry && entry->mark != MenuMark::slider
	                       ? MNC_EXECUTE
	                       : MNC_SELECT);
}
}
