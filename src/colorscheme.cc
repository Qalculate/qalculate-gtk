/*
    Qalculate (GTK UI)

    This program is free software; you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation; either version 2 of the License, or
    (at your option) any later version.
*/

#include <gtk/gtk.h>

#include "colorscheme.h"

#if defined(__APPLE__)

// No XDG desktop portal: behaves like the default theme
void color_scheme_follow_system(bool) {}

#else

#include "mainwindow.h"
#include "historyview.h"

extern bool b_busy_result;

static gboolean refresh_colors(gpointer) {
	// reload_history() would invalidate the history entry of a result that is being added
	if(b_busy_result) return TRUE;
	update_colors(false);
	reload_history();
	return FALSE;
}

#ifdef _WIN32

#include <gdk/gdkwin32.h>
#include <windows.h>
#include <dwmapi.h>

#ifndef DWMWA_USE_IMMERSIVE_DARK_MODE
#	define DWMWA_USE_IMMERSIVE_DARK_MODE 20
#endif

extern int gtk_theme;

static bool following = false, dark_title_bars = false, change_pending = false;
static gulong map_hook_id = 0;
static GtkCssProvider *accent_provider = NULL;

// Settings > Personalization > Colors > Choose your default app mode
static bool windows_apps_use_dark() {
	DWORD v = 1, size = sizeof(v);
	if(RegGetValueA(HKEY_CURRENT_USER, "Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize", "AppsUseLightTheme", RRF_RT_REG_DWORD, NULL, &v, &size) != ERROR_SUCCESS) return false;
	return v == 0;
}

// Accent color and text selection colors of the theme, from the Windows settings.
// AccentPalette holds 8 RGBA shades of the accent color, lightest first. Windows 11 apps
// use SystemAccentColorLight2 (index 1) on dark backgrounds and SystemAccentColorDark1 (index 4) on light ones.
// Text selection uses the system highlight colors, not the accent color.
static void update_accent(bool dark) {
	if(!accent_provider) {
		accent_provider = gtk_css_provider_new();
		gtk_style_context_add_provider_for_screen(gdk_screen_get_default(), GTK_STYLE_PROVIDER(accent_provider), GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
	}
	DWORD hl = GetSysColor(COLOR_HIGHLIGHT), hl_text = GetSysColor(COLOR_HIGHLIGHTTEXT);
	gchar *css = g_strdup_printf("@define-color w11_selection #%02x%02x%02x;\n@define-color w11_selection_fg #%02x%02x%02x;\n", GetRValue(hl), GetGValue(hl), GetBValue(hl), GetRValue(hl_text), GetGValue(hl_text), GetBValue(hl_text));
	BYTE p[32];
	DWORD size = sizeof(p);
	// without AccentPalette, the theme's default accent color is kept
	if(RegGetValueA(HKEY_CURRENT_USER, "Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Accent", "AccentPalette", RRF_RT_REG_BINARY, NULL, p, &size) == ERROR_SUCCESS && size >= sizeof(p)) {
		int i = (dark ? 1 : 4) * 4;
		gchar *css_accent = g_strdup_printf("%s@define-color w11_accent #%02x%02x%02x;", css, p[i], p[i + 1], p[i + 2]);
		g_free(css);
		css = css_accent;
	}
	gtk_css_provider_load_from_data(accent_provider, css, -1, NULL);
	g_free(css);
}

static void set_title_bar(GtkWidget *w) {
	GdkWindow *win = gtk_widget_get_window(w);
	if(!win) return;
	HWND hwnd = (HWND) gdk_win32_window_get_handle(win);
	BOOL dark = dark_title_bars;
	DwmSetWindowAttribute(hwnd, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof(dark));
	// repaint the non-client area of windows that are already shown
	SetWindowPos(hwnd, NULL, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
}

static gboolean on_widget_map(GSignalInvocationHint*, guint, const GValue *params, gpointer) {
	GObject *o = (GObject*) g_value_get_object(&params[0]);
	if(GTK_IS_WINDOW(o) && gtk_widget_is_toplevel(GTK_WIDGET(o))) set_title_bar(GTK_WIDGET(o));
	return TRUE;
}

static void update_title_bars(bool dark) {
	dark_title_bars = dark;
	if(!map_hook_id) map_hook_id = g_signal_add_emission_hook(g_signal_lookup("map", GTK_TYPE_WIDGET), 0, on_widget_map, NULL, NULL);
	GList *list = gtk_window_list_toplevels();
	for(GList *l = list; l != NULL; l = l->next) {
		if(gtk_widget_get_mapped(GTK_WIDGET(l->data))) set_title_bar(GTK_WIDGET(l->data));
	}
	g_list_free(list);
}

static void apply_windows_colors() {
	if(gtk_theme < 0) {
		bool dark = windows_apps_use_dark();
		g_object_set(gtk_settings_get_default(), "gtk-application-prefer-dark-theme", dark, NULL);
		update_title_bars(dark);
	} else {
		update_accent(gtk_theme % 2 == 1);
		update_title_bars(gtk_theme % 2 == 1);
		g_object_set(gtk_settings_get_default(), "gtk-application-prefer-dark-theme", FALSE, NULL);
	}
}

static gboolean on_windows_colors_changed(gpointer) {
	change_pending = false;
	if(!following) return FALSE;
	apply_windows_colors();
	// refresh now, or retry until the result has been added to the history
	if(refresh_colors(NULL)) g_timeout_add_full(G_PRIORITY_DEFAULT_IDLE, 100, refresh_colors, NULL, NULL);
	return FALSE;
}


// WM_SETTINGCHANGE "ImmersiveColorSet" is sent to every top-level window when the app mode or accent color changes,
// WM_SYSCOLORCHANGE when the system colors (e.g. the highlight color) change
static GdkFilterReturn on_message(GdkXEvent *xevent, GdkEvent*, gpointer) {
	MSG *msg = (MSG*) xevent;
	if(((msg->message == WM_SETTINGCHANGE && msg->lParam && lstrcmpW((LPCWSTR) msg->lParam, L"ImmersiveColorSet") == 0) || msg->message == WM_SYSCOLORCHANGE) && !change_pending) {
		change_pending = true;
		g_idle_add(on_windows_colors_changed, NULL);
	}
	return GDK_FILTER_CONTINUE;
}

void color_scheme_follow_system(bool follow) {
	if(!gtk_settings_get_default()) return;
	if(follow) {
		if(!following) gdk_window_add_filter(NULL, on_message, NULL);
		following = true;
		apply_windows_colors();
		return;
	}
	if(following) {
		gdk_window_remove_filter(NULL, on_message, NULL);
		following = false;
		g_object_set(gtk_settings_get_default(), "gtk-application-prefer-dark-theme", FALSE, NULL);
	}
	// title bars match an explicitly chosen dark theme
	update_title_bars(gtk_theme % 2 == 1);
}

#else

#define PORTAL_BUS_NAME "org.freedesktop.portal.Desktop"
#define PORTAL_OBJECT_PATH "/org/freedesktop/portal/desktop"
#define PORTAL_SETTINGS_INTERFACE "org.freedesktop.portal.Settings"
#define APPEARANCE_NAMESPACE "org.freedesktop.appearance"
#define COLOR_SCHEME_KEY "color-scheme"
// Values of color-scheme: 0 = no preference, 1 = prefer dark, 2 = prefer light
#define COLOR_SCHEME_PREFER_DARK 1

static GDBusConnection *session_bus = NULL;
static guint setting_changed_id = 0;

// No preference is treated as light, like libadwaita does
static void apply_color_scheme(GVariant *value) {
	// Read wraps the value in additional variants
	GVariant *v = g_variant_ref(value);
	while(g_variant_is_of_type(v, G_VARIANT_TYPE_VARIANT)) {
		GVariant *inner = g_variant_get_variant(v);
		g_variant_unref(v);
		v = inner;
	}
	if(g_variant_is_of_type(v, G_VARIANT_TYPE_UINT32)) {
		gboolean dark = g_variant_get_uint32(v) == COLOR_SCHEME_PREFER_DARK;
		g_object_set(gtk_settings_get_default(), "gtk-application-prefer-dark-theme", dark, NULL);
	}
	g_variant_unref(v);
}

static void on_setting_changed(GDBusConnection*, const gchar*, const gchar*, const gchar*, const gchar*, GVariant *parameters, gpointer) {
	if(!g_variant_is_of_type(parameters, G_VARIANT_TYPE("(ssv)"))) return;
	const gchar *name_space = NULL, *key = NULL;
	GVariant *value = NULL;
	g_variant_get(parameters, "(&s&sv)", &name_space, &key, &value);
	if(g_strcmp0(name_space, APPEARANCE_NAMESPACE) == 0 && g_strcmp0(key, COLOR_SCHEME_KEY) == 0) {
		apply_color_scheme(value);
		// refresh now, or retry until the result has been added to the history
		if(refresh_colors(NULL)) g_timeout_add_full(G_PRIORITY_DEFAULT_IDLE, 100, refresh_colors, NULL, NULL);
	}
	g_variant_unref(value);
}

void color_scheme_follow_system(bool follow) {
	GtkSettings *settings = gtk_settings_get_default();
	if(!settings || follow == (setting_changed_id != 0)) return;
	if(!follow) {
		g_dbus_connection_signal_unsubscribe(session_bus, setting_changed_id);
		setting_changed_id = 0;
		// following only starts when the setting is disabled
		g_object_set(settings, "gtk-application-prefer-dark-theme", FALSE, NULL);
		return;
	}
	// keep a dark variant requested by the user's GTK configuration (e.g. settings.ini)
	gboolean prefer_dark = FALSE;
	g_object_get(settings, "gtk-application-prefer-dark-theme", &prefer_dark, NULL);
	if(prefer_dark) return;
	if(!session_bus) session_bus = g_bus_get_sync(G_BUS_TYPE_SESSION, NULL, NULL);
	if(!session_bus) return;
	setting_changed_id = g_dbus_connection_signal_subscribe(session_bus, PORTAL_BUS_NAME, PORTAL_SETTINGS_INTERFACE, "SettingChanged", PORTAL_OBJECT_PATH, APPEARANCE_NAMESPACE, G_DBUS_SIGNAL_FLAGS_NONE, on_setting_changed, NULL, NULL);
	// Read is deprecated in favour of ReadOne, but supported by all versions of the portal
	GVariant *reply = g_dbus_connection_call_sync(session_bus, PORTAL_BUS_NAME, PORTAL_OBJECT_PATH, PORTAL_SETTINGS_INTERFACE, "Read", g_variant_new("(ss)", APPEARANCE_NAMESPACE, COLOR_SCHEME_KEY), G_VARIANT_TYPE("(v)"), G_DBUS_CALL_FLAGS_NONE, 1000, NULL, NULL);
	// without reply (no portal or no color-scheme setting) the theme is unchanged until the setting changes
	if(!reply) return;
	GVariant *value = NULL;
	g_variant_get(reply, "(v)", &value);
	apply_color_scheme(value);
	g_variant_unref(value);
	g_variant_unref(reply);
}

#endif /* _WIN32 */

#endif
