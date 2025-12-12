// colossus-file — lightweight GTK3 file manager (C++)
// v1.0 (stabilized):
//  - Places + Devices sidebar (mount/unmount/eject + unmounted volumes)
//  - FIX: mount/unmount no longer crashes (all UI refresh deferred & coalesced)
//  - Back/Forward/Home/Up/Refresh navigation history
//  - Search filter + toggles (Name/Size/Type/Modified)
//  - Sorting via TreeView headers (Name/Size/Type/Modified)
//  - Right-click list: New Folder, New File, Open Terminal Here, Rename, Delete, Delete Permanently
//  - Keyboard: F2 rename, Del trash, Shift+Del permanent delete
//  - Right-click Trash in sidebar: Empty Trash…
//
// Build: make
// Run:   ./colossus-file

#include <gtk/gtk.h>
#include <gio/gio.h>

#include <string>
#include <vector>
#include <algorithm>
#include <cctype>

// Sidebar row keys
static const char* ROW_KIND   = "colossus.row.kind";   // "header" | "place" | "mount" | "volume"
static const char* ROW_URI    = "colossus.row.uri";    // URI string
static const char* ROW_OBJREF = "colossus.row.objref"; // GObject* (GMount or GVolume)

struct App {
    GtkWidget* window{};
    GtkWidget* path_entry{};
    GtkWidget* search_entry{};

    GtkWidget* back_btn{};
    GtkWidget* fwd_btn{};
    GtkWidget* home_btn{};
    GtkWidget* up_btn{};
    GtkWidget* refresh_btn{};

    GtkWidget* t_name{};
    GtkWidget* t_size{};
    GtkWidget* t_type{};
    GtkWidget* t_mtime{};

    GtkWidget* paned{};
    GtkWidget* sidebar{};
    GtkWidget* scroller_left{};
    GtkWidget* scroller_right{};
    GtkWidget* tree{};

    GtkListStore* store{};
    GtkTreeModel* filter_model{};
    GtkTreeModel* sort_model{};

    GFile* cwd{};
    std::vector<GFile*> back_stack;
    std::vector<GFile*> fwd_stack;

    GVolumeMonitor* vmon{};

    // Filter flags
    bool f_name = true;
    bool f_size = false;
    bool f_type = false;
    bool f_mtime = false;

    // Coalesce refresh requests (mount/unmount signals can spam)
    bool refresh_pending = false;

    enum {
        COL_ICON = 0,
        COL_NAME,
        COL_SIZE,       // display string
        COL_TYPE,
        COL_MTIME,      // display string
        COL_IS_DIR,
        COL_URI,

        // sort keys
        COL_SIZE_BYTES, // int64
        COL_MTIME_TS,   // int64

        N_COLS
    };
};

// ───────────────────────────────────────────────
// Small helpers
// ───────────────────────────────────────────────

static void apply_icon_theme_preference() {
    if (GtkSettings* s = gtk_settings_get_default()) {
        // Prefer Papirus-Dark if installed; harmless fallback if not.
        g_object_set(G_OBJECT(s), "gtk-icon-theme-name", "Papirus-Dark", NULL);
    }
}

static void show_error(GtkWindow* parent, const char* title, const char* msg) {
    GtkWidget* d = gtk_message_dialog_new(parent, GTK_DIALOG_MODAL,
                                         GTK_MESSAGE_ERROR, GTK_BUTTONS_CLOSE,
                                         "%s", title);
    if (msg && *msg)
        gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(d), "%s", msg);
    gtk_dialog_run(GTK_DIALOG(d));
    gtk_widget_destroy(d);
}

static bool confirm_generic(GtkWindow* parent, const char* primary, const char* secondary,
                            const char* ok_label) {
    GtkWidget* d = gtk_message_dialog_new(parent, GTK_DIALOG_MODAL,
                                         GTK_MESSAGE_QUESTION, GTK_BUTTONS_NONE,
                                         "%s", primary);
    if (secondary && *secondary)
        gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(d), "%s", secondary);

    gtk_dialog_add_buttons(GTK_DIALOG(d),
                           "_Cancel", GTK_RESPONSE_CANCEL,
                           ok_label ? ok_label : "_OK", GTK_RESPONSE_OK,
                           NULL);
    gtk_dialog_set_default_response(GTK_DIALOG(d), GTK_RESPONSE_CANCEL);

    int r = gtk_dialog_run(GTK_DIALOG(d));
    gtk_widget_destroy(d);
    return (r == GTK_RESPONSE_OK);
}

static std::string human_size(goffset bytes) {
    const char* units[] = {"B","KB","MB","GB","TB"};
    double s = (double)bytes;
    int u = 0;
    while (s >= 1024.0 && u < 4) { s /= 1024.0; u++; }
    char buf[64];
    if (u == 0) g_snprintf(buf, sizeof(buf), "%lld %s", (long long)bytes, units[u]);
    else        g_snprintf(buf, sizeof(buf), "%.1f %s", s, units[u]);
    return buf;
}

static std::string to_lower(std::string s) {
    for (auto& c : s) c = (char)std::tolower((unsigned char)c);
    return s;
}

static void open_with_default_app(const char* uri) {
    if (!uri || !*uri) return;
    GError* err = nullptr;
    if (!g_app_info_launch_default_for_uri(uri, nullptr, &err)) {
        if (err) { g_warning("launch_default_for_uri: %s", err->message); g_error_free(err); }
    }
}

static void set_entry_path(App* a) {
    if (!a || !a->cwd) return;
    if (char* path = g_file_get_path(a->cwd)) {
        gtk_entry_set_text(GTK_ENTRY(a->path_entry), path);
        g_free(path);
        return;
    }
    char* uri = g_file_get_uri(a->cwd);
    gtk_entry_set_text(GTK_ENTRY(a->path_entry), uri ? uri : "");
    g_free(uri);
}

static GdkPixbuf* load_icon(GtkWidget* for_widget, const char* icon_name, int size) {
    GtkIconTheme* theme = gtk_icon_theme_get_for_screen(gtk_widget_get_screen(for_widget));
    GError* err = nullptr;
    GdkPixbuf* pix = gtk_icon_theme_load_icon(theme, icon_name, size,
                                              GTK_ICON_LOOKUP_FORCE_SIZE, &err);
    if (!pix && err) g_error_free(err);
    return pix;
}

static GdkPixbuf* file_icon(App* a, gboolean is_dir, const char* content_type) {
    if (is_dir) {
        if (auto p = load_icon(a->window, "folder", 18)) return p;
        return load_icon(a->window, "folder-symbolic", 18);
    }
    if (content_type && *content_type) {
        GIcon* gicon = g_content_type_get_icon(content_type);
        if (gicon) {
            if (G_IS_THEMED_ICON(gicon)) {
                const char* const* names = g_themed_icon_get_names(G_THEMED_ICON(gicon));
                if (names) {
                    for (int i = 0; names[i]; i++) {
                        if (auto p = load_icon(a->window, names[i], 18)) {
                            g_object_unref(gicon);
                            return p;
                        }
                    }
                }
            }
            g_object_unref(gicon);
        }
    }
    if (auto p = load_icon(a->window, "text-x-generic", 18)) return p;
    return load_icon(a->window, "unknown", 18);
}

// Forward decls
static void populate(App* a);
static void sidebar_rebuild(App* a);
static void set_cwd(App* a, GFile* dir, bool record_history);

// ───────────────────────────────────────────────
// Deferred refresh (FIX for mount/unmount crash)
// ───────────────────────────────────────────────

static gboolean deferred_refresh_cb(gpointer data) {
    App* a = (App*)data;
    a->refresh_pending = false;
    sidebar_rebuild(a);
    populate(a);
    return G_SOURCE_REMOVE;
}

static void request_refresh(App* a) {
    if (!a) return;
    if (a->refresh_pending) return;
    a->refresh_pending = true;
    g_idle_add(deferred_refresh_cb, a);
}

// ───────────────────────────────────────────────
// Filtering
// ───────────────────────────────────────────────

static gboolean filter_visible_func(GtkTreeModel* model, GtkTreeIter* iter, gpointer user_data) {
    App* a = (App*)user_data;
    const char* q = gtk_entry_get_text(GTK_ENTRY(a->search_entry));
    if (!q || !*q) return TRUE;

    std::string query = to_lower(q);

    char* name=nullptr; char* size=nullptr; char* type=nullptr; char* mtime=nullptr;
    gtk_tree_model_get(model, iter,
                       App::COL_NAME, &name,
                       App::COL_SIZE, &size,
                       App::COL_TYPE, &type,
                       App::COL_MTIME, &mtime,
                       -1);

    auto match = [&](const char* s)->bool {
        if (!s) return false;
        return to_lower(s).find(query) != std::string::npos;
    };

    bool ok = false;
    if (a->f_name)  ok = ok || match(name);
    if (a->f_size)  ok = ok || match(size);
    if (a->f_type)  ok = ok || match(type);
    if (a->f_mtime) ok = ok || match(mtime);

    g_free(name); g_free(size); g_free(type); g_free(mtime);
    return ok ? TRUE : FALSE;
}

static void refilter(App* a) {
    if (!a || !a->filter_model) return;
    gtk_tree_model_filter_refilter(GTK_TREE_MODEL_FILTER(a->filter_model));
}

// ───────────────────────────────────────────────
// Populate file list
// ───────────────────────────────────────────────

static void clear_store(App* a) { gtk_list_store_clear(a->store); }

static void populate(App* a) {
    if (!a || !a->cwd) return;

    clear_store(a);

    GError* err = nullptr;
    GFileEnumerator* en = g_file_enumerate_children(
        a->cwd,
        "standard::name,standard::type,standard::size,standard::content-type,time::modified,standard::display-name",
        G_FILE_QUERY_INFO_NONE,
        nullptr,
        &err
    );

    if (!en) {
        if (err) { g_warning("enumerate failed: %s", err->message); g_error_free(err); }
        set_entry_path(a);
        return;
    }

    for (;;) {
        GFileInfo* info = g_file_enumerator_next_file(en, nullptr, &err);
        if (!info) break;

        const char* name = g_file_info_get_name(info);
        const char* disp = g_file_info_get_display_name(info);
        gboolean is_dir = (g_file_info_get_file_type(info) == G_FILE_TYPE_DIRECTORY);

        goffset size_bytes = g_file_info_get_size(info);
        const char* ctype = g_file_info_get_content_type(info);

        gint64 mtime_ts = 0;
        char mtime_buf[64] = {0};
        if (GDateTime* mdt = g_file_info_get_modification_date_time(info)) {
            gchar* s = g_date_time_format(mdt, "%Y-%m-%d %H:%M");
            g_strlcpy(mtime_buf, s ? s : "", sizeof(mtime_buf));
            g_free(s);
            mtime_ts = g_date_time_to_unix(mdt);
            g_date_time_unref(mdt);
        }

        std::string size_s = is_dir ? "" : human_size(size_bytes);
        std::string type_s;
        if (is_dir) type_s = "Folder";
        else if (ctype) {
            char* desc = g_content_type_get_description(ctype);
            type_s = desc ? desc : "";
            g_free(desc);
        }

        GFile* child = g_file_get_child(a->cwd, name ? name : "");
        char* uri = g_file_get_uri(child);

        GtkTreeIter it;
        gtk_list_store_append(a->store, &it);

        GdkPixbuf* icon = file_icon(a, is_dir, ctype);

        gtk_list_store_set(a->store, &it,
                           App::COL_ICON, icon,
                           App::COL_NAME, disp ? disp : (name ? name : ""),
                           App::COL_SIZE, size_s.c_str(),
                           App::COL_TYPE, type_s.c_str(),
                           App::COL_MTIME, mtime_buf,
                           App::COL_IS_DIR, is_dir,
                           App::COL_URI, uri ? uri : "",
                           App::COL_SIZE_BYTES, (gint64)size_bytes,
                           App::COL_MTIME_TS, (gint64)mtime_ts,
                           -1);

        if (icon) g_object_unref(icon);
        g_free(uri);
        g_object_unref(child);
        g_object_unref(info);
    }

    if (err) { g_warning("enumerator error: %s", err->message); g_error_free(err); }

    g_object_unref(en);
    set_entry_path(a);
    refilter(a);
}

// ───────────────────────────────────────────────
// Navigation history
// ───────────────────────────────────────────────

static void update_nav_buttons(App* a) {
    gtk_widget_set_sensitive(a->back_btn, !a->back_stack.empty());
    gtk_widget_set_sensitive(a->fwd_btn, !a->fwd_stack.empty());
}

static void set_cwd(App* a, GFile* dir, bool record_history) {
    if (!a || !dir) return;

    if (record_history && a->cwd) {
        a->back_stack.push_back((GFile*)g_object_ref(a->cwd));
        for (auto* f : a->fwd_stack) g_object_unref(f);
        a->fwd_stack.clear();
    }

    if (a->cwd) g_object_unref(a->cwd);
    a->cwd = (GFile*)g_object_ref(dir);

    populate(a);
    update_nav_buttons(a);
}

static void go_up(App* a) {
    if (!a || !a->cwd) return;
    if (GFile* parent = g_file_get_parent(a->cwd)) {
        set_cwd(a, parent, true);
        g_object_unref(parent);
    }
}

static void go_home(App* a) {
    const char* home = g_get_home_dir();
    if (!home) return;
    GFile* f = g_file_new_for_path(home);
    set_cwd(a, f, true);
    g_object_unref(f);
}

static void go_back(App* a) {
    if (!a || a->back_stack.empty() || !a->cwd) return;
    GFile* prev = a->back_stack.back();
    a->back_stack.pop_back();

    a->fwd_stack.push_back((GFile*)g_object_ref(a->cwd));
    set_cwd(a, prev, false);
    g_object_unref(prev);
}

static void go_forward(App* a) {
    if (!a || a->fwd_stack.empty() || !a->cwd) return;
    GFile* next = a->fwd_stack.back();
    a->fwd_stack.pop_back();

    a->back_stack.push_back((GFile*)g_object_ref(a->cwd));
    set_cwd(a, next, false);
    g_object_unref(next);
}

// ───────────────────────────────────────────────
// Create items + terminal
// ───────────────────────────────────────────────

static std::string prompt_text(GtkWindow* parent,
                               const char* title,
                               const char* label_text,
                               const char* initial_text) {
    GtkWidget* dialog = gtk_dialog_new_with_buttons(title, parent, GTK_DIALOG_MODAL,
                                                    "_Cancel", GTK_RESPONSE_CANCEL,
                                                    "_OK", GTK_RESPONSE_OK,
                                                    NULL);

    GtkWidget* content = gtk_dialog_get_content_area(GTK_DIALOG(dialog));
    GtkWidget* box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    gtk_container_set_border_width(GTK_CONTAINER(box), 10);

    GtkWidget* label = gtk_label_new(label_text);
    gtk_widget_set_halign(label, GTK_ALIGN_START);

    GtkWidget* entry = gtk_entry_new();
    gtk_entry_set_activates_default(GTK_ENTRY(entry), TRUE);
    if (initial_text) gtk_entry_set_text(GTK_ENTRY(entry), initial_text);

    gtk_box_pack_start(GTK_BOX(box), label, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(box), entry, FALSE, FALSE, 0);
    gtk_container_add(GTK_CONTAINER(content), box);

    gtk_dialog_set_default_response(GTK_DIALOG(dialog), GTK_RESPONSE_OK);
    gtk_widget_show_all(dialog);

    std::string out;
    if (gtk_dialog_run(GTK_DIALOG(dialog)) == GTK_RESPONSE_OK) {
        const char* text = gtk_entry_get_text(GTK_ENTRY(entry));
        if (text) out = text;
    }
    gtk_widget_destroy(dialog);
    return out;
}

static void create_folder_here(App* a) {
    std::string name = prompt_text(GTK_WINDOW(a->window), "New Folder", "Folder name:", "");
    if (name.empty()) return;

    GFile* child = g_file_get_child(a->cwd, name.c_str());
    GError* err = nullptr;
    if (!g_file_make_directory(child, nullptr, &err)) {
        if (err) { show_error(GTK_WINDOW(a->window), "Create folder failed", err->message); g_error_free(err); }
    }
    g_object_unref(child);
    populate(a);
}

static void create_file_here(App* a) {
    std::string name = prompt_text(GTK_WINDOW(a->window), "New File", "File name:", "");
    if (name.empty()) return;

    GFile* child = g_file_get_child(a->cwd, name.c_str());
    GError* err = nullptr;
    GFileOutputStream* os = g_file_create(child, G_FILE_CREATE_NONE, nullptr, &err);
    if (!os) {
        if (err) { show_error(GTK_WINDOW(a->window), "Create file failed", err->message); g_error_free(err); }
        g_object_unref(child);
        return;
    }
    g_output_stream_close(G_OUTPUT_STREAM(os), nullptr, nullptr);
    g_object_unref(os);
    g_object_unref(child);
    populate(a);
}

static void open_terminal_here(App* a) {
    char* path = g_file_get_path(a->cwd);
    if (!path) return;

    const char* candidates[] = {
        "colossus-terminal",
        "kitty", "foot", "alacritty",
        "gnome-terminal", "konsole", "xfce4-terminal",
        "xterm",
        nullptr
    };

    const char* term = nullptr;
    for (int i = 0; candidates[i]; i++) {
        if (g_find_program_in_path(candidates[i])) { term = candidates[i]; break; }
    }

    if (!term) {
        show_error(GTK_WINDOW(a->window), "No terminal found",
                   "Couldn't find a terminal in PATH (colossus-terminal, kitty, foot, gnome-terminal, etc.)");
        g_free(path);
        return;
    }

    gchar* qpath = g_shell_quote(path);
    gchar* cmd = g_strdup_printf("cd %s && exec %s", qpath, term);
    gchar* argv[] = { (gchar*)"/bin/sh", (gchar*)"-lc", cmd, nullptr };

    GError* err = nullptr;
    if (!g_spawn_async(nullptr, argv, nullptr, G_SPAWN_SEARCH_PATH, nullptr, nullptr, nullptr, &err)) {
        if (err) { show_error(GTK_WINDOW(a->window), "Failed to open terminal", err->message); g_error_free(err); }
    }

    g_free(cmd);
    g_free(qpath);
    g_free(path);
}

// ───────────────────────────────────────────────
// Selection helpers
// ───────────────────────────────────────────────

static std::vector<std::string> get_selected_uris(App* a) {
    std::vector<std::string> out;
    GtkTreeSelection* sel = gtk_tree_view_get_selection(GTK_TREE_VIEW(a->tree));
    if (!sel) return out;

    GList* rows = gtk_tree_selection_get_selected_rows(sel, nullptr);
    for (GList* l = rows; l; l = l->next) {
        GtkTreePath* path = (GtkTreePath*)l->data;

        GtkTreeIter it_sort;
        if (gtk_tree_model_get_iter(GTK_TREE_MODEL(a->sort_model), &it_sort, path)) {
            char* uri = nullptr;
            gtk_tree_model_get(GTK_TREE_MODEL(a->sort_model), &it_sort, App::COL_URI, &uri, -1);
            if (uri && *uri) out.emplace_back(uri);
            g_free(uri);
        }
        gtk_tree_path_free(path);
    }
    g_list_free(rows);
    return out;
}

static bool get_single_selected(App* a, std::string& uri_out, std::string& name_out, bool& is_dir_out) {
    auto uris = get_selected_uris(a);
    if (uris.size() != 1) return false;
    uri_out = uris[0];

    GtkTreeSelection* sel = gtk_tree_view_get_selection(GTK_TREE_VIEW(a->tree));
    if (!sel) return false;

    GList* rows = gtk_tree_selection_get_selected_rows(sel, nullptr);
    if (!rows) return false;

    GtkTreePath* path = (GtkTreePath*)rows->data;
    GtkTreeIter it_sort;
    if (gtk_tree_model_get_iter(GTK_TREE_MODEL(a->sort_model), &it_sort, path)) {
        char* n = nullptr;
        gboolean isdir = FALSE;
        gtk_tree_model_get(GTK_TREE_MODEL(a->sort_model), &it_sort,
                           App::COL_NAME, &n,
                           App::COL_IS_DIR, &isdir,
                           -1);
        if (n) { name_out = n; g_free(n); }
        is_dir_out = (isdir != FALSE);
    }

    for (GList* l = rows; l; l = l->next) gtk_tree_path_free((GtkTreePath*)l->data);
    g_list_free(rows);
    return true;
}

// ───────────────────────────────────────────────
// Delete / Trash / Empty Trash + Rename
// ───────────────────────────────────────────────

static bool confirm_delete(GtkWindow* parent, bool permanent) {
    const char* primary = permanent ? "Permanently delete the selected item(s)?"
                                    : "Move the selected item(s) to Trash?";
    const char* secondary = permanent ? "This cannot be undone."
                                      : "You can restore items from Trash later.";
    return confirm_generic(parent, primary, secondary, permanent ? "_Delete Permanently" : "_Delete");
}

static void delete_uris(App* a, const std::vector<std::string>& uris, bool permanent) {
    if (!a || uris.empty()) return;
    if (!confirm_delete(GTK_WINDOW(a->window), permanent)) return;

    for (const auto& uri : uris) {
        GFile* f = g_file_new_for_uri(uri.c_str());
        GError* err = nullptr;

        gboolean ok = permanent ? g_file_delete(f, nullptr, &err)
                                : g_file_trash(f, nullptr, &err);

        if (!ok && err) {
            show_error(GTK_WINDOW(a->window), "Delete failed", err->message);
            g_error_free(err);
        }
        g_object_unref(f);
    }
    populate(a);
}

static void delete_selected(App* a, bool permanent) {
    auto uris = get_selected_uris(a);
    if (uris.empty()) return;
    delete_uris(a, uris, permanent);
}

static void empty_trash(App* a) {
    if (!a) return;
    if (!confirm_generic(GTK_WINDOW(a->window),
                         "Empty Trash?",
                         "This will permanently delete everything in Trash.",
                         "_Empty Trash")) return;

    GFile* trash = g_file_new_for_uri("trash:///");
    GError* err = nullptr;

    GFileEnumerator* en = g_file_enumerate_children(
        trash, "standard::name,standard::type",
        G_FILE_QUERY_INFO_NONE, nullptr, &err);

    if (!en) {
        if (err) { show_error(GTK_WINDOW(a->window), "Empty Trash failed", err->message); g_error_free(err); }
        g_object_unref(trash);
        return;
    }

    for (;;) {
        GFileInfo* info = g_file_enumerator_next_file(en, nullptr, &err);
        if (!info) break;

        const char* name = g_file_info_get_name(info);
        if (name && *name) {
            GFile* child = g_file_get_child(trash, name);
            GError* derr = nullptr;
            if (!g_file_delete(child, nullptr, &derr)) {
                if (derr) { show_error(GTK_WINDOW(a->window), "Empty Trash failed", derr->message); g_error_free(derr); }
            }
            g_object_unref(child);
        }
        g_object_unref(info);
    }

    if (err) { show_error(GTK_WINDOW(a->window), "Empty Trash failed", err->message); g_error_free(err); }

    g_object_unref(en);
    g_object_unref(trash);
    populate(a);
}

static void rename_selected(App* a) {
    std::string uri, oldname;
    bool isdir = false;
    if (!get_single_selected(a, uri, oldname, isdir)) {
        show_error(GTK_WINDOW(a->window), "Rename", "Select exactly one item to rename.");
        return;
    }

    std::string newname = prompt_text(GTK_WINDOW(a->window), "Rename", "New name:", oldname.c_str());
    if (newname.empty() || newname == oldname) return;

    GFile* f = g_file_new_for_uri(uri.c_str());
    GError* err = nullptr;
    GFile* nf = g_file_set_display_name(f, newname.c_str(), nullptr, &err);

    if (!nf) {
        if (err) { show_error(GTK_WINDOW(a->window), "Rename failed", err->message); g_error_free(err); }
        g_object_unref(f);
        return;
    }

    g_object_unref(nf);
    g_object_unref(f);
    populate(a);
}

// ───────────────────────────────────────────────
// Tree view (store -> filter -> sort)
// ───────────────────────────────────────────────

static gboolean on_tree_button_press(GtkWidget* widget, GdkEventButton* ev, gpointer user_data);
static gboolean on_tree_key_press(GtkWidget*, GdkEventKey* ev, gpointer user_data);
static void on_row_activated(GtkTreeView*, GtkTreePath*, GtkTreeViewColumn*, gpointer user_data);

static GtkWidget* make_tree(App* a) {
    a->store = gtk_list_store_new(
        App::N_COLS,
        GDK_TYPE_PIXBUF,
        G_TYPE_STRING,
        G_TYPE_STRING,
        G_TYPE_STRING,
        G_TYPE_STRING,
        G_TYPE_BOOLEAN,
        G_TYPE_STRING,
        G_TYPE_INT64,
        G_TYPE_INT64
    );

    a->filter_model = GTK_TREE_MODEL(gtk_tree_model_filter_new(GTK_TREE_MODEL(a->store), nullptr));
    gtk_tree_model_filter_set_visible_func(GTK_TREE_MODEL_FILTER(a->filter_model),
                                           filter_visible_func, a, nullptr);

    a->sort_model = GTK_TREE_MODEL(gtk_tree_model_sort_new_with_model(a->filter_model));

    GtkWidget* view = gtk_tree_view_new_with_model(a->sort_model);
    gtk_tree_view_set_headers_visible(GTK_TREE_VIEW(view), TRUE);

    GtkTreeSelection* sel = gtk_tree_view_get_selection(GTK_TREE_VIEW(view));
    gtk_tree_selection_set_mode(sel, GTK_SELECTION_MULTIPLE);

    // Name column (icon + text)
    GtkTreeViewColumn* col_name = gtk_tree_view_column_new();
    gtk_tree_view_column_set_title(col_name, "Name");
    gtk_tree_view_column_set_sort_column_id(col_name, App::COL_NAME);

    GtkCellRenderer* rp = gtk_cell_renderer_pixbuf_new();
    gtk_tree_view_column_pack_start(col_name, rp, FALSE);
    gtk_tree_view_column_add_attribute(col_name, rp, "pixbuf", App::COL_ICON);

    GtkCellRenderer* rt = gtk_cell_renderer_text_new();
    gtk_tree_view_column_pack_start(col_name, rt, TRUE);
    gtk_tree_view_column_add_attribute(col_name, rt, "text", App::COL_NAME);

    gtk_tree_view_append_column(GTK_TREE_VIEW(view), col_name);

    GtkTreeViewColumn* col_size = gtk_tree_view_column_new_with_attributes(
        "Size", gtk_cell_renderer_text_new(), "text", App::COL_SIZE, NULL);
    gtk_tree_view_column_set_sort_column_id(col_size, App::COL_SIZE_BYTES);
    gtk_tree_view_append_column(GTK_TREE_VIEW(view), col_size);

    GtkTreeViewColumn* col_type = gtk_tree_view_column_new_with_attributes(
        "Type", gtk_cell_renderer_text_new(), "text", App::COL_TYPE, NULL);
    gtk_tree_view_column_set_sort_column_id(col_type, App::COL_TYPE);
    gtk_tree_view_append_column(GTK_TREE_VIEW(view), col_type);

    GtkTreeViewColumn* col_mtime = gtk_tree_view_column_new_with_attributes(
        "Modified", gtk_cell_renderer_text_new(), "text", App::COL_MTIME, NULL);
    gtk_tree_view_column_set_sort_column_id(col_mtime, App::COL_MTIME_TS);
    gtk_tree_view_append_column(GTK_TREE_VIEW(view), col_mtime);

    gtk_tree_sortable_set_sort_column_id(GTK_TREE_SORTABLE(a->sort_model),
                                         App::COL_NAME, GTK_SORT_ASCENDING);

    g_signal_connect(view, "row-activated", G_CALLBACK(on_row_activated), a);
    g_signal_connect(view, "button-press-event", G_CALLBACK(on_tree_button_press), a);
    g_signal_connect(view, "key-press-event", G_CALLBACK(on_tree_key_press), a);

    return view;
}

// ───────────────────────────────────────────────
// Tree callbacks
// ───────────────────────────────────────────────

static void on_row_activated(GtkTreeView*, GtkTreePath* path, GtkTreeViewColumn*, gpointer user_data) {
    App* a = (App*)user_data;

    GtkTreeIter it_sort;
    if (!gtk_tree_model_get_iter(GTK_TREE_MODEL(a->sort_model), &it_sort, path)) return;

    gboolean is_dir = FALSE;
    char* uri = nullptr;
    gtk_tree_model_get(GTK_TREE_MODEL(a->sort_model), &it_sort,
                       App::COL_IS_DIR, &is_dir,
                       App::COL_URI, &uri,
                       -1);

    if (!uri) return;

    if (is_dir) {
        GFile* f = g_file_new_for_uri(uri);
        set_cwd(a, f, true);
        g_object_unref(f);
    } else {
        open_with_default_app(uri);
    }
    g_free(uri);
}

static void on_path_activate(GtkEntry* e, gpointer user_data) {
    App* a = (App*)user_data;
    const char* text = gtk_entry_get_text(e);
    if (!text || !*text) return;

    GFile* f = nullptr;
    if (g_str_has_prefix(text, "file://") || g_str_has_prefix(text, "trash://") ||
        g_str_has_prefix(text, "smb://")  || g_str_has_prefix(text, "ftp://") ||
        g_str_has_prefix(text, "http://") || g_str_has_prefix(text, "https://")) {
        f = g_file_new_for_uri(text);
    } else {
        f = g_file_new_for_path(text);
    }

    GError* err = nullptr;
    GFileInfo* info = g_file_query_info(f, "standard::type", G_FILE_QUERY_INFO_NONE, nullptr, &err);
    if (info) {
        if (g_file_info_get_file_type(info) == G_FILE_TYPE_DIRECTORY) set_cwd(a, f, true);
        g_object_unref(info);
    } else if (err) {
        show_error(GTK_WINDOW(a->window), "Invalid path", err->message);
        g_error_free(err);
    }
    g_object_unref(f);
}

static void on_search_changed(GtkEditable*, gpointer user_data) { refilter((App*)user_data); }

static void on_toggle_filter(GtkToggleButton* b, gpointer user_data) {
    App* a = (App*)user_data;
    const char* name = gtk_widget_get_name(GTK_WIDGET(b));
    bool on = gtk_toggle_button_get_active(b);

    if (g_strcmp0(name, "f_name") == 0)  a->f_name  = on;
    if (g_strcmp0(name, "f_size") == 0)  a->f_size  = on;
    if (g_strcmp0(name, "f_type") == 0)  a->f_type  = on;
    if (g_strcmp0(name, "f_mtime") == 0) a->f_mtime = on;

    if (!a->f_name && !a->f_size && !a->f_type && !a->f_mtime) {
        a->f_name = true;
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(a->t_name), TRUE);
    }
    refilter(a);
}

static gboolean on_tree_key_press(GtkWidget*, GdkEventKey* ev, gpointer user_data) {
    App* a = (App*)user_data;

    if (ev->keyval == GDK_KEY_F2) {
        rename_selected(a);
        return TRUE;
    }

    if (ev->keyval == GDK_KEY_Delete || ev->keyval == GDK_KEY_KP_Delete) {
        bool permanent = (ev->state & GDK_SHIFT_MASK);
        delete_selected(a, permanent);
        return TRUE;
    }
    return FALSE;
}

// List context menu
static void on_menu_new_folder(GtkMenuItem*, gpointer u) { create_folder_here((App*)u); }
static void on_menu_new_file(GtkMenuItem*, gpointer u) { create_file_here((App*)u); }
static void on_menu_open_terminal(GtkMenuItem*, gpointer u) { open_terminal_here((App*)u); }
static void on_menu_rename(GtkMenuItem*, gpointer u) { rename_selected((App*)u); }
static void on_menu_delete(GtkMenuItem*, gpointer u) { delete_selected((App*)u, false); }
static void on_menu_delete_perm(GtkMenuItem*, gpointer u) { delete_selected((App*)u, true); }

static gboolean on_tree_button_press(GtkWidget* widget, GdkEventButton* ev, gpointer user_data) {
    App* a = (App*)user_data;

    if (ev->type == GDK_BUTTON_PRESS && ev->button == 3) {
        // Select row under pointer (so context actions apply)
        GtkTreePath* path = nullptr;
        if (gtk_tree_view_get_path_at_pos(GTK_TREE_VIEW(widget),
                                          (gint)ev->x, (gint)ev->y,
                                          &path, nullptr, nullptr, nullptr)) {
            GtkTreeSelection* sel = gtk_tree_view_get_selection(GTK_TREE_VIEW(widget));
            gtk_tree_selection_unselect_all(sel);
            gtk_tree_selection_select_path(sel, path);
            gtk_tree_path_free(path);
        }

        GtkWidget* menu = gtk_menu_new();

        GtkWidget* mi_folder = gtk_menu_item_new_with_label("New Folder…");
        GtkWidget* mi_file   = gtk_menu_item_new_with_label("New File…");
        GtkWidget* mi_term   = gtk_menu_item_new_with_label("Open Terminal Here");
        GtkWidget* sep1      = gtk_separator_menu_item_new();
        GtkWidget* mi_rename = gtk_menu_item_new_with_label("Rename…");
        GtkWidget* sep2      = gtk_separator_menu_item_new();
        GtkWidget* mi_del    = gtk_menu_item_new_with_label("Delete");
        GtkWidget* mi_delp   = gtk_menu_item_new_with_label("Delete Permanently");

        g_signal_connect(mi_folder, "activate", G_CALLBACK(on_menu_new_folder), a);
        g_signal_connect(mi_file,   "activate", G_CALLBACK(on_menu_new_file), a);
        g_signal_connect(mi_term,   "activate", G_CALLBACK(on_menu_open_terminal), a);
        g_signal_connect(mi_rename, "activate", G_CALLBACK(on_menu_rename), a);
        g_signal_connect(mi_del,    "activate", G_CALLBACK(on_menu_delete), a);
        g_signal_connect(mi_delp,   "activate", G_CALLBACK(on_menu_delete_perm), a);

        gtk_menu_shell_append(GTK_MENU_SHELL(menu), mi_folder);
        gtk_menu_shell_append(GTK_MENU_SHELL(menu), mi_file);
        gtk_menu_shell_append(GTK_MENU_SHELL(menu), mi_term);
        gtk_menu_shell_append(GTK_MENU_SHELL(menu), sep1);
        gtk_menu_shell_append(GTK_MENU_SHELL(menu), mi_rename);
        gtk_menu_shell_append(GTK_MENU_SHELL(menu), sep2);
        gtk_menu_shell_append(GTK_MENU_SHELL(menu), mi_del);
        gtk_menu_shell_append(GTK_MENU_SHELL(menu), mi_delp);

        gtk_widget_show_all(menu);
#if GTK_CHECK_VERSION(3,22,0)
        gtk_menu_popup_at_pointer(GTK_MENU(menu), (GdkEvent*)ev);
#else
        gtk_menu_popup(GTK_MENU(menu), nullptr, nullptr, nullptr, nullptr, ev->button, ev->time);
#endif
        return TRUE;
    }
    return FALSE;
}

// ───────────────────────────────────────────────
// Sidebar (Places + Devices)
// ───────────────────────────────────────────────

static GtkWidget* sidebar_row_header(const char* title) {
    GtkWidget* row = gtk_list_box_row_new();
    GtkWidget* box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_container_set_border_width(GTK_CONTAINER(box), 8);

    GtkWidget* label = gtk_label_new(title);
    gtk_widget_set_halign(label, GTK_ALIGN_START);

    PangoAttrList* attrs = pango_attr_list_new();
    pango_attr_list_insert(attrs, pango_attr_weight_new(PANGO_WEIGHT_BOLD));
    gtk_label_set_attributes(GTK_LABEL(label), attrs);
    pango_attr_list_unref(attrs);

    gtk_box_pack_start(GTK_BOX(box), label, TRUE, TRUE, 0);
    gtk_container_add(GTK_CONTAINER(row), box);

    g_object_set_data_full(G_OBJECT(row), ROW_KIND, g_strdup("header"), g_free);
    return row;
}

static GtkWidget* sidebar_row_item(const char* icon_name, const char* label,
                                  const char* kind, const char* uri, GObject* obj_ref) {
    GtkWidget* row = gtk_list_box_row_new();
    GtkWidget* box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_container_set_border_width(GTK_CONTAINER(box), 6);

    GtkWidget* img = gtk_image_new_from_icon_name(icon_name, GTK_ICON_SIZE_MENU);
    GtkWidget* lab = gtk_label_new(label);
    gtk_widget_set_halign(lab, GTK_ALIGN_START);

    gtk_box_pack_start(GTK_BOX(box), img, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(box), lab, TRUE, TRUE, 0);
    gtk_container_add(GTK_CONTAINER(row), box);

    g_object_set_data_full(G_OBJECT(row), ROW_KIND, g_strdup(kind), g_free);
    if (uri) g_object_set_data_full(G_OBJECT(row), ROW_URI, g_strdup(uri), g_free);

    if (obj_ref) {
        g_object_ref(obj_ref);
        g_object_set_data_full(G_OBJECT(row), ROW_OBJREF, obj_ref, (GDestroyNotify)g_object_unref);
    }

    return row;
}

static void sidebar_clear(App* a) {
    GList* children = gtk_container_get_children(GTK_CONTAINER(a->sidebar));
    for (GList* l = children; l; l = l->next) gtk_widget_destroy(GTK_WIDGET(l->data));
    g_list_free(children);
}

static void sidebar_add_places(App* a) {
    gtk_container_add(GTK_CONTAINER(a->sidebar), sidebar_row_header("Places"));

    const char* home = g_get_home_dir();
    if (home) {
        gchar* home_uri = g_filename_to_uri(home, nullptr, nullptr);
        gtk_container_add(GTK_CONTAINER(a->sidebar),
                          sidebar_row_item("user-home", "Home", "place", home_uri, nullptr));
        g_free(home_uri);
    }

    auto add_user_dir = [&](GUserDirectory dir, const char* icon, const char* label) {
        const char* p = g_get_user_special_dir(dir);
        if (!p) return;
        gchar* u = g_filename_to_uri(p, nullptr, nullptr);
        gtk_container_add(GTK_CONTAINER(a->sidebar),
                          sidebar_row_item(icon, label, "place", u, nullptr));
        g_free(u);
    };

    add_user_dir(G_USER_DIRECTORY_DESKTOP,   "user-desktop",     "Desktop");
    add_user_dir(G_USER_DIRECTORY_DOCUMENTS, "folder-documents", "Documents");
    add_user_dir(G_USER_DIRECTORY_DOWNLOAD,  "folder-download",  "Downloads");
    add_user_dir(G_USER_DIRECTORY_MUSIC,     "folder-music",     "Music");
    add_user_dir(G_USER_DIRECTORY_PICTURES,  "folder-pictures",  "Pictures");
    add_user_dir(G_USER_DIRECTORY_VIDEOS,    "folder-videos",    "Videos");

    gtk_container_add(GTK_CONTAINER(a->sidebar),
                      sidebar_row_item("drive-harddisk", "Filesystem", "place", "file:///", nullptr));
    gtk_container_add(GTK_CONTAINER(a->sidebar),
                      sidebar_row_item("user-trash", "Trash", "place", "trash:///", nullptr));
}

static void sidebar_add_devices(App* a) {
    gtk_container_add(GTK_CONTAINER(a->sidebar), sidebar_row_header("Devices"));

    // Mounted mounts
    GList* mounts = g_volume_monitor_get_mounts(a->vmon);
    for (GList* l = mounts; l; l = l->next) {
        GMount* m = G_MOUNT(l->data);
        char* name = g_mount_get_name(m);
        GFile* root = g_mount_get_root(m);
        char* uri = root ? g_file_get_uri(root) : nullptr;

        gtk_container_add(GTK_CONTAINER(a->sidebar),
                          sidebar_row_item("drive-harddisk", name ? name : "Device",
                                           "mount", uri ? uri : "", G_OBJECT(m)));

        if (uri) g_free(uri);
        if (root) g_object_unref(root);
        if (name) g_free(name);
        g_object_unref(m);
    }
    g_list_free(mounts);

    // Unmounted volumes
    GList* vols = g_volume_monitor_get_volumes(a->vmon);
    for (GList* l = vols; l; l = l->next) {
        GVolume* v = G_VOLUME(l->data);

        if (g_volume_get_mount(v)) { g_object_unref(v); continue; }

        char* name = g_volume_get_name(v);
        gtk_container_add(GTK_CONTAINER(a->sidebar),
                          sidebar_row_item("drive-removable-media", name ? name : "Volume",
                                           "volume", nullptr, G_OBJECT(v)));

        if (name) g_free(name);
        g_object_unref(v);
    }
    g_list_free(vols);
}

static void sidebar_rebuild(App* a) {
    sidebar_clear(a);
    sidebar_add_places(a);
    sidebar_add_devices(a);
    gtk_widget_show_all(a->sidebar);
}

// Volume monitor signals can happen during mount/unmount -> defer them
static void on_volume_monitor_changed(GVolumeMonitor*, gpointer user_data) {
    request_refresh((App*)user_data);
}

// Async callbacks (also defer)
static void on_volume_mount_done(GObject* source, GAsyncResult* res, gpointer user_data) {
    App* a = (App*)user_data;
    GVolume* v = G_VOLUME(source);

    GError* err = nullptr;
    if (!g_volume_mount_finish(v, res, &err)) {
        if (err) { show_error(GTK_WINDOW(a->window), "Mount failed", err->message); g_error_free(err); }
        request_refresh(a);
        return;
    }

    // Jump into mount root safely (in idle)
    if (GMount* m = g_volume_get_mount(v)) {
        if (GFile* root = g_mount_get_root(m)) {
            // schedule set_cwd after this callback returns
            struct Jump { App* a; GFile* root; };
            auto* j = new Jump{ a, (GFile*)g_object_ref(root) };
            g_idle_add_full(G_PRIORITY_DEFAULT_IDLE,
                            [](gpointer p)->gboolean{
                                auto* j = (Jump*)p;
                                set_cwd(j->a, j->root, true);
                                g_object_unref(j->root);
                                delete j;
                                return G_SOURCE_REMOVE;
                            }, j, nullptr);
            g_object_unref(root);
        }
        g_object_unref(m);
    }

    request_refresh(a);
}

static void on_mount_unmount_done(GObject* source, GAsyncResult* res, gpointer user_data) {
    App* a = (App*)user_data;
    GMount* m = G_MOUNT(source);

    GError* err = nullptr;
    if (!g_mount_unmount_with_operation_finish(m, res, &err)) {
        if (err) { show_error(GTK_WINDOW(a->window), "Unmount failed", err->message); g_error_free(err); }
    }
    request_refresh(a);
}

static void on_mount_eject_done(GObject* source, GAsyncResult* res, gpointer user_data) {
    App* a = (App*)user_data;
    GMount* m = G_MOUNT(source);

    GError* err = nullptr;
    if (!g_mount_eject_with_operation_finish(m, res, &err)) {
        if (err) { show_error(GTK_WINDOW(a->window), "Eject failed", err->message); g_error_free(err); }
    }
    request_refresh(a);
}

static void sidebar_open_row(App* a, GtkListBoxRow* row) {
    const char* kind = (const char*)g_object_get_data(G_OBJECT(row), ROW_KIND);
    if (!kind || g_strcmp0(kind, "header") == 0) return;

    if (g_strcmp0(kind, "place") == 0 || g_strcmp0(kind, "mount") == 0) {
        const char* uri = (const char*)g_object_get_data(G_OBJECT(row), ROW_URI);
        if (!uri || !*uri) return;
        GFile* f = g_file_new_for_uri(uri);
        set_cwd(a, f, true);
        g_object_unref(f);
        return;
    }

    if (g_strcmp0(kind, "volume") == 0) {
        GObject* obj = (GObject*)g_object_get_data(G_OBJECT(row), ROW_OBJREF);
        if (!obj) return;
        GVolume* v = G_VOLUME(obj);

        GMountOperation* op = gtk_mount_operation_new(GTK_WINDOW(a->window));
        g_volume_mount(v, G_MOUNT_MOUNT_NONE, op, nullptr, on_volume_mount_done, a);
        g_object_unref(op);
    }
}

static void on_sidebar_row_activated(GtkListBox*, GtkListBoxRow* row, gpointer user_data) {
    sidebar_open_row((App*)user_data, row);
}

// Context menu actions for Devices must NOT capture GtkListBoxRow*
struct SbAction { App* a; GObject* obj; int action; }; // 1=mount,2=unmount,3=eject

static void sb_action_destroy(gpointer data, GClosure*) {
    auto* s = (SbAction*)data;
    if (s->obj) g_object_unref(s->obj);
    delete s;
}

static void on_sb_action(GtkMenuItem*, gpointer user_data) {
    auto* s = (SbAction*)user_data;
    if (!s || !s->a || !s->obj) return;

    if (s->action == 1) {
        GVolume* v = G_VOLUME(s->obj);
        GMountOperation* op = gtk_mount_operation_new(GTK_WINDOW(s->a->window));
        g_volume_mount(v, G_MOUNT_MOUNT_NONE, op, nullptr, on_volume_mount_done, s->a);
        g_object_unref(op);
    } else if (s->action == 2) {
        GMount* m = G_MOUNT(s->obj);
        GMountOperation* op = gtk_mount_operation_new(GTK_WINDOW(s->a->window));
        g_mount_unmount_with_operation(m, G_MOUNT_UNMOUNT_NONE, op, nullptr, on_mount_unmount_done, s->a);
        g_object_unref(op);
    } else if (s->action == 3) {
        GMount* m = G_MOUNT(s->obj);
        GMountOperation* op = gtk_mount_operation_new(GTK_WINDOW(s->a->window));
        g_mount_eject_with_operation(m, G_MOUNT_UNMOUNT_NONE, op, nullptr, on_mount_eject_done, s->a);
        g_object_unref(op);
    }
}

static void on_empty_trash(GtkMenuItem*, gpointer user_data) { empty_trash((App*)user_data); }

static gboolean on_sidebar_button_press(GtkWidget* widget, GdkEventButton* ev, gpointer user_data) {
    App* a = (App*)user_data;
    if (ev->type != GDK_BUTTON_PRESS || ev->button != 3) return FALSE;

    GtkListBoxRow* row = gtk_list_box_get_row_at_y(GTK_LIST_BOX(widget), (gint)ev->y);
    if (!row) return FALSE;

    const char* kind = (const char*)g_object_get_data(G_OBJECT(row), ROW_KIND);
    if (!kind || g_strcmp0(kind, "header") == 0) return FALSE;

    // Right-click Trash -> Empty Trash…
    if (g_strcmp0(kind, "place") == 0) {
        const char* uri = (const char*)g_object_get_data(G_OBJECT(row), ROW_URI);
        if (uri && g_strcmp0(uri, "trash:///") == 0) {
            GtkWidget* menu = gtk_menu_new();
            GtkWidget* mi_empty = gtk_menu_item_new_with_label("Empty Trash…");
            g_signal_connect(mi_empty, "activate", G_CALLBACK(on_empty_trash), a);
            gtk_menu_shell_append(GTK_MENU_SHELL(menu), mi_empty);

            gtk_widget_show_all(menu);
#if GTK_CHECK_VERSION(3,22,0)
            gtk_menu_popup_at_pointer(GTK_MENU(menu), (GdkEvent*)ev);
#else
            gtk_menu_popup(GTK_MENU(menu), nullptr, nullptr, nullptr, nullptr, ev->button, ev->time);
#endif
            return TRUE;
        }
        return FALSE;
    }

    // Devices menu
    GObject* obj = (GObject*)g_object_get_data(G_OBJECT(row), ROW_OBJREF);
    if (!obj) return FALSE;

    GtkWidget* menu = gtk_menu_new();

    if (g_strcmp0(kind, "volume") == 0) {
        GtkWidget* mi_mount = gtk_menu_item_new_with_label("Mount");
        auto* s = new SbAction{ a, (GObject*)g_object_ref(obj), 1 };
        g_signal_connect_data(mi_mount, "activate", G_CALLBACK(on_sb_action), s, sb_action_destroy, (GConnectFlags)0);
        gtk_menu_shell_append(GTK_MENU_SHELL(menu), mi_mount);

    } else if (g_strcmp0(kind, "mount") == 0) {
        GtkWidget* mi_unmount = gtk_menu_item_new_with_label("Unmount");
        GtkWidget* mi_eject   = gtk_menu_item_new_with_label("Eject");

        auto* s1 = new SbAction{ a, (GObject*)g_object_ref(obj), 2 };
        g_signal_connect_data(mi_unmount, "activate", G_CALLBACK(on_sb_action), s1, sb_action_destroy, (GConnectFlags)0);

        auto* s2 = new SbAction{ a, (GObject*)g_object_ref(obj), 3 };
        g_signal_connect_data(mi_eject, "activate", G_CALLBACK(on_sb_action), s2, sb_action_destroy, (GConnectFlags)0);

        gtk_menu_shell_append(GTK_MENU_SHELL(menu), mi_unmount);
        gtk_menu_shell_append(GTK_MENU_SHELL(menu), mi_eject);
    } else {
        gtk_widget_destroy(menu);
        return FALSE;
    }

    gtk_widget_show_all(menu);
#if GTK_CHECK_VERSION(3,22,0)
    gtk_menu_popup_at_pointer(GTK_MENU(menu), (GdkEvent*)ev);
#else
    gtk_menu_popup(GTK_MENU(menu), nullptr, nullptr, nullptr, nullptr, ev->button, ev->time);
#endif
    return TRUE;
}

// ───────────────────────────────────────────────
// Toolbar button callbacks
// ───────────────────────────────────────────────

static void on_refresh(GtkButton*, gpointer user_data) { populate((App*)user_data); }
static void on_up(GtkButton*, gpointer user_data) { go_up((App*)user_data); }
static void on_home(GtkButton*, gpointer user_data) { go_home((App*)user_data); }
static void on_back(GtkButton*, gpointer user_data) { go_back((App*)user_data); }
static void on_forward(GtkButton*, gpointer user_data) { go_forward((App*)user_data); }

static void on_destroy(GtkWidget*, gpointer user_data) {
    App* a = (App*)user_data;

    if (a->cwd) g_object_unref(a->cwd);
    a->cwd = nullptr;

    for (auto* f : a->back_stack) g_object_unref(f);
    for (auto* f : a->fwd_stack) g_object_unref(f);
    a->back_stack.clear();
    a->fwd_stack.clear();

    if (a->vmon) g_object_unref(a->vmon);
    a->vmon = nullptr;
}

// ───────────────────────────────────────────────
// main
// ───────────────────────────────────────────────

int main(int argc, char** argv) {
    gtk_init(&argc, &argv);
    apply_icon_theme_preference();

    App a;

    a.window = gtk_window_new(GTK_WINDOW_TOPLEVEL);
    gtk_window_set_title(GTK_WINDOW(a.window), "Colossus File");
    gtk_window_set_default_size(GTK_WINDOW(a.window), 1120, 680);

    g_signal_connect(a.window, "destroy", G_CALLBACK(on_destroy), &a);
    g_signal_connect(a.window, "destroy", G_CALLBACK(gtk_main_quit), NULL);

    GtkWidget* vbox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_container_add(GTK_CONTAINER(a.window), vbox);

    // Top bar
    GtkWidget* bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_widget_set_margin_start(bar, 8);
    gtk_widget_set_margin_end(bar, 8);
    gtk_widget_set_margin_top(bar, 8);
    gtk_widget_set_margin_bottom(bar, 8);
    gtk_box_pack_start(GTK_BOX(vbox), bar, FALSE, FALSE, 0);

    a.back_btn = gtk_button_new_with_label("<");
    gtk_widget_set_tooltip_text(a.back_btn, "Back");
    gtk_box_pack_start(GTK_BOX(bar), a.back_btn, FALSE, FALSE, 0);
    g_signal_connect(a.back_btn, "clicked", G_CALLBACK(on_back), &a);

    a.fwd_btn = gtk_button_new_with_label(">");
    gtk_widget_set_tooltip_text(a.fwd_btn, "Forward");
    gtk_box_pack_start(GTK_BOX(bar), a.fwd_btn, FALSE, FALSE, 0);
    g_signal_connect(a.fwd_btn, "clicked", G_CALLBACK(on_forward), &a);

    a.home_btn = gtk_button_new_from_icon_name("go-home", GTK_ICON_SIZE_BUTTON);
    gtk_widget_set_tooltip_text(a.home_btn, "Home");
    gtk_box_pack_start(GTK_BOX(bar), a.home_btn, FALSE, FALSE, 0);
    g_signal_connect(a.home_btn, "clicked", G_CALLBACK(on_home), &a);

    a.up_btn = gtk_button_new_from_icon_name("go-up", GTK_ICON_SIZE_BUTTON);
    gtk_widget_set_tooltip_text(a.up_btn, "Up");
    gtk_box_pack_start(GTK_BOX(bar), a.up_btn, FALSE, FALSE, 0);
    g_signal_connect(a.up_btn, "clicked", G_CALLBACK(on_up), &a);

    a.refresh_btn = gtk_button_new_from_icon_name("view-refresh", GTK_ICON_SIZE_BUTTON);
    gtk_widget_set_tooltip_text(a.refresh_btn, "Refresh");
    gtk_box_pack_start(GTK_BOX(bar), a.refresh_btn, FALSE, FALSE, 0);
    g_signal_connect(a.refresh_btn, "clicked", G_CALLBACK(on_refresh), &a);

    a.path_entry = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(a.path_entry), "/path or file:// URI");
    gtk_box_pack_start(GTK_BOX(bar), a.path_entry, TRUE, TRUE, 0);
    g_signal_connect(a.path_entry, "activate", G_CALLBACK(on_path_activate), &a);

    a.search_entry = gtk_search_entry_new();
    gtk_widget_set_tooltip_text(a.search_entry, "Filter");
    gtk_box_pack_start(GTK_BOX(bar), a.search_entry, FALSE, FALSE, 0);
    gtk_widget_set_size_request(a.search_entry, 220, -1);
    g_signal_connect(a.search_entry, "changed", G_CALLBACK(on_search_changed), &a);

    // Filter toggles
    a.t_name = gtk_toggle_button_new_with_label("Name");
    gtk_widget_set_name(a.t_name, "f_name");
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(a.t_name), TRUE);
    gtk_box_pack_start(GTK_BOX(bar), a.t_name, FALSE, FALSE, 0);
    g_signal_connect(a.t_name, "toggled", G_CALLBACK(on_toggle_filter), &a);

    a.t_size = gtk_toggle_button_new_with_label("Size");
    gtk_widget_set_name(a.t_size, "f_size");
    gtk_box_pack_start(GTK_BOX(bar), a.t_size, FALSE, FALSE, 0);
    g_signal_connect(a.t_size, "toggled", G_CALLBACK(on_toggle_filter), &a);

    a.t_type = gtk_toggle_button_new_with_label("Type");
    gtk_widget_set_name(a.t_type, "f_type");
    gtk_box_pack_start(GTK_BOX(bar), a.t_type, FALSE, FALSE, 0);
    g_signal_connect(a.t_type, "toggled", G_CALLBACK(on_toggle_filter), &a);

    a.t_mtime = gtk_toggle_button_new_with_label("Modified");
    gtk_widget_set_name(a.t_mtime, "f_mtime");
    gtk_box_pack_start(GTK_BOX(bar), a.t_mtime, FALSE, FALSE, 0);
    g_signal_connect(a.t_mtime, "toggled", G_CALLBACK(on_toggle_filter), &a);

    // Paned layout
    a.paned = gtk_paned_new(GTK_ORIENTATION_HORIZONTAL);
    gtk_box_pack_start(GTK_BOX(vbox), a.paned, TRUE, TRUE, 0);

    // Sidebar
    a.sidebar = gtk_list_box_new();
    gtk_list_box_set_selection_mode(GTK_LIST_BOX(a.sidebar), GTK_SELECTION_SINGLE);
    g_signal_connect(a.sidebar, "row-activated", G_CALLBACK(on_sidebar_row_activated), &a);
    g_signal_connect(a.sidebar, "button-press-event", G_CALLBACK(on_sidebar_button_press), &a);

    a.scroller_left = gtk_scrolled_window_new(NULL, NULL);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(a.scroller_left),
                                   GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_container_add(GTK_CONTAINER(a.scroller_left), a.sidebar);

    // File list
    a.tree = make_tree(&a);
    a.scroller_right = gtk_scrolled_window_new(NULL, NULL);
    gtk_container_add(GTK_CONTAINER(a.scroller_right), a.tree);

    gtk_paned_pack1(GTK_PANED(a.paned), a.scroller_left, FALSE, FALSE);
    gtk_paned_pack2(GTK_PANED(a.paned), a.scroller_right, TRUE, FALSE);
    gtk_paned_set_position(GTK_PANED(a.paned), 240);

    // Volume monitor
    a.vmon = g_volume_monitor_get();
    g_object_ref(a.vmon);

    g_signal_connect(a.vmon, "mount-added",        G_CALLBACK(on_volume_monitor_changed), &a);
    g_signal_connect(a.vmon, "mount-removed",      G_CALLBACK(on_volume_monitor_changed), &a);
    g_signal_connect(a.vmon, "mount-changed",      G_CALLBACK(on_volume_monitor_changed), &a);
    g_signal_connect(a.vmon, "volume-added",       G_CALLBACK(on_volume_monitor_changed), &a);
    g_signal_connect(a.vmon, "volume-removed",     G_CALLBACK(on_volume_monitor_changed), &a);
    g_signal_connect(a.vmon, "drive-connected",    G_CALLBACK(on_volume_monitor_changed), &a);
    g_signal_connect(a.vmon, "drive-disconnected", G_CALLBACK(on_volume_monitor_changed), &a);

    sidebar_rebuild(&a);

    // Start at home
    const char* home = g_get_home_dir();
    a.cwd = g_file_new_for_path(home ? home : "/");
    populate(&a);
    update_nav_buttons(&a);

    gtk_widget_show_all(a.window);
    gtk_main();
    return 0;
}
