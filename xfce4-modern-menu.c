#include <gtk/gtk.h>
#include <gio/gio.h>
#include <gio/gdesktopappinfo.h>
#include <string.h>
#include <stdio.h>

#ifndef MENU_VERSION
#define MENU_VERSION "1.3"
#endif

#define APP_ID  "org.xfce.ModernMenu"
#define SELF_ID "xfce4-modern-menu.desktop"

/* programa aberto ao clicar no usuário (ID .desktop = nome + ".desktop") */
#define USER_MANAGER "gerenciador-usuario"

#define WIN_W   720
#define WIN_H   560
#define SHADOW  0    /* sem margem: janela encostada no painel */

static gboolean daemon_start = FALSE;   /* --daemon: pré-carrega sem mostrar */

#if GLIB_CHECK_VERSION(2, 74, 0)
#define APP_FLAGS G_APPLICATION_DEFAULT_FLAGS
#else
#define APP_FLAGS G_APPLICATION_FLAGS_NONE
#endif

/* ------------------------------------------------------------------ */
/* Categorias                                                          */
/* ------------------------------------------------------------------ */

enum {
    CAT_FAV, CAT_ALL, CAT_UTIL, CAT_DEV, CAT_EDU, CAT_GAME, CAT_GFX,
    CAT_NET, CAT_MEDIA, CAT_OFFICE, CAT_SETTINGS, CAT_SYSTEM, CAT_OTHER,
    N_CATS
};

typedef struct {
    const char *label;
    const char *icon;
    const char *tokens;   /* categorias freedesktop separadas por ';' */
} Category;

static const Category CATS[N_CATS] = {
    [CAT_ALL]      = { "Todos",         "view-grid-symbolic",                NULL },
    [CAT_FAV]      = { "Favoritos",     "starred-symbolic",                  NULL },
    [CAT_UTIL]     = { "Acessórios",    "applications-utilities-symbolic",   "Utility;Accessibility;" },
    [CAT_DEV]      = { "Desenvolvimento","applications-development-symbolic","Development;" },
    [CAT_EDU]      = { "Educação",      "applications-science-symbolic",     "Education;Science;" },
    [CAT_GAME]     = { "Jogos",         "applications-games-symbolic",       "Game;" },
    [CAT_GFX]      = { "Gráficos",      "applications-graphics-symbolic",    "Graphics;" },
    [CAT_NET]      = { "Internet",      "applications-internet-symbolic",    "Network;WebBrowser;Email;" },
    [CAT_MEDIA]    = { "Multimídia",    "applications-multimedia-symbolic",  "AudioVideo;Audio;Video;" },
    [CAT_OFFICE]   = { "Escritório",    "applications-office-symbolic",      "Office;" },
    [CAT_SETTINGS] = { "Configurações", "preferences-system-symbolic",       "Settings;" },
    [CAT_SYSTEM]   = { "Sistema",       "applications-system-symbolic",      "System;Monitor;" },
    [CAT_OTHER]    = { "Outros",        "view-more-symbolic",                NULL },
};

/* ------------------------------------------------------------------ */
/* Estado global                                                       */
/* ------------------------------------------------------------------ */

typedef struct {
    GtkWidget     *win, *entry, *sidebar, *list, *title, *placeholder;
    GtkWidget     *cat_rows[N_CATS];
    GtkAdjustment *list_vadj;
    int            cur_cat;
    char          *query;          /* texto da busca, normalizado */
    gboolean       menu_open;      /* menu de contexto aberto */
    gboolean       was_active;     /* janela já recebeu foco */
    gboolean       rebuild_pending;
    gint64         last_hide;
    GPtrArray     *favs;           /* IDs .desktop favoritos, em ordem */
    char          *fav_path;
    /* aparência (config.ini, seção [Appearance]) */
    int            width, height, icon_size, font_scale, sidebar_width;
    gboolean       hover_cat;       /* trocar de categoria ao passar o mouse */
    GtkWidget     *root, *sb_scroll;
    GtkCssProvider *dyn_css;
    /* otimizações */
    int            req_w, req_h;     /* último tamanho pedido à janela */
    gboolean       sort_special;     /* a ordenação atual não é alfabética */
    gboolean       in_apply;         /* evita refiltrar duas vezes */
    char          *apps_sig;         /* assinatura da lista de apps */
    guint          icon_src;         /* carregamento preguiçoso de ícones */
    int            icon_next;
} Ctx;

static Ctx C;

static int
cfg_int (GKeyFile *kf, const char *key, int def, int lo, int hi)
{
    GError *e = NULL;
    int v = g_key_file_get_integer (kf, "Appearance", key, &e);
    if (e) { g_error_free (e); return def; }
    return CLAMP (v, lo, hi);
}

static void
load_appearance (void)
{
    char *path = g_build_filename (g_get_user_config_dir (),
                                   "xfce4-modern-menu", "config.ini", NULL);
    GKeyFile *kf = g_key_file_new ();
    g_key_file_load_from_file (kf, path, G_KEY_FILE_NONE, NULL);

    C.width         = cfg_int (kf, "width",         WIN_W, 400, 1600);
    C.height        = cfg_int (kf, "height",        WIN_H, 300, 1400);
    C.sidebar_width = cfg_int (kf, "sidebar_width", 200,   120, 360);
    C.icon_size     = cfg_int (kf, "icon_size",     36,    16,  64);
    C.font_scale    = cfg_int (kf, "font_scale",    100,   70,  160);
    C.hover_cat     = g_key_file_get_boolean (kf, "Menu", "hover_category", NULL);

    g_key_file_free (kf);
    g_free (path);
}

static void
icon_resize_cb (GtkWidget *row, gpointer data)
{
    (void) data;
    GtkWidget *img = g_object_get_data (G_OBJECT (row), "icon");
    if (!img) return;
    gtk_widget_set_size_request (img, C.icon_size, C.icon_size);
    gtk_image_set_pixel_size (GTK_IMAGE (img), C.icon_size);
}

/* carrega os ícones aos poucos, sem travar a interface */
static void
load_row_icon (GtkWidget *row)
{
    GtkWidget *img = g_object_get_data (G_OBJECT (row), "icon");
    GIcon *gi = g_object_get_data (G_OBJECT (row), "gicon");
    if (!img) return;
    if (gi) gtk_image_set_from_gicon (GTK_IMAGE (img), gi, GTK_ICON_SIZE_DND);
    else    gtk_image_set_from_icon_name (GTK_IMAGE (img), "application-x-executable", GTK_ICON_SIZE_DND);
    gtk_image_set_pixel_size (GTK_IMAGE (img), C.icon_size);
    g_object_set_data (G_OBJECT (row), "gicon", NULL);
    g_object_set_data (G_OBJECT (row), "icon_done", GINT_TO_POINTER (1));
}

static gboolean
icon_idle (gpointer data)
{
    (void) data;
    for (int n = 0; n < 24; n++) {
        GtkListBoxRow *r = gtk_list_box_get_row_at_index (GTK_LIST_BOX (C.list), C.icon_next++);
        if (!r) { C.icon_src = 0; return G_SOURCE_REMOVE; }
        load_row_icon (GTK_WIDGET (r));
    }
    return G_SOURCE_CONTINUE;
}

static void
icons_finish_now (void)
{
    if (!C.icon_src) return;
    g_source_remove (C.icon_src);
    C.icon_src = 0;
    for (;; ) {
        GtkListBoxRow *r = gtk_list_box_get_row_at_index (GTK_LIST_BOX (C.list), C.icon_next++);
        if (!r) break;
        load_row_icon (GTK_WIDGET (r));
    }
}

static void
apply_appearance (void)
{
    gtk_widget_set_size_request (C.root, C.width, C.height);
    C.req_w = C.width; C.req_h = C.height;
    gtk_widget_set_size_request (C.sb_scroll, C.sidebar_width, -1);

    char *css = g_strdup_printf (".menu-root { font-size: %d%%; }", C.font_scale);
    gtk_css_provider_load_from_data (C.dyn_css, css, -1, NULL);
    g_free (css);

    gtk_container_foreach (GTK_CONTAINER (C.list), icon_resize_cb, NULL);
}

/* aba exibida ao abrir: Favoritos, se existir algum; senão Todos */
static int
default_cat (void)
{
    return (C.favs && C.favs->len > 0) ? CAT_FAV : CAT_ALL;
}

static void hide_menu (void);
static void apply_filters (void);
static void apply_query (void);

/* ------------------------------------------------------------------ */
/* Utilidades                                                          */
/* ------------------------------------------------------------------ */

/* minúsculas + remove acentos (NFD sem marcas combinantes) */
static char *
fold (const char *s)
{
    char *n = g_utf8_normalize (s ? s : "", -1, G_NORMALIZE_NFD);
    GString *o = g_string_new (NULL);
    for (const char *p = n; *p; p = g_utf8_next_char (p)) {
        gunichar c = g_utf8_get_char (p);
        if (g_unichar_combining_class (c) != 0)
            continue;
        g_string_append_unichar (o, g_unichar_tolower (c));
    }
    g_free (n);
    return g_string_free (o, FALSE);
}

static void
run_command (const char *cmd)
{
    GError *err = NULL;
    if (!g_spawn_command_line_async (cmd, &err)) {
        g_warning ("Falha ao executar '%s': %s", cmd, err->message);
        g_error_free (err);
    }
}

/* ------------------------------------------------------------------ */
/* Favoritos                                                           */
/* ------------------------------------------------------------------ */

static int
fav_index (const char *id)
{
    if (!id) return -1;
    for (guint i = 0; i < C.favs->len; i++)
        if (g_strcmp0 (g_ptr_array_index (C.favs, i), id) == 0)
            return (int) i;
    return -1;
}

static void
favs_load (void)
{
    C.favs = g_ptr_array_new_with_free_func (g_free);
    C.fav_path = g_build_filename (g_get_user_config_dir (),
                                   "xfce4-modern-menu", "favorites.ini", NULL);

    GKeyFile *kf = g_key_file_new ();
    if (g_key_file_load_from_file (kf, C.fav_path, G_KEY_FILE_NONE, NULL)) {
        gsize n = 0;
        gchar **ids = g_key_file_get_string_list (kf, "Favorites", "ids", &n, NULL);
        for (gsize i = 0; ids && i < n; i++)
            if (fav_index (ids[i]) < 0)
                g_ptr_array_add (C.favs, g_strdup (ids[i]));
        g_strfreev (ids);
    }
    g_key_file_free (kf);
}

static void
favs_save (void)
{
    GKeyFile *kf = g_key_file_new ();
    g_key_file_set_string_list (kf, "Favorites", "ids",
                                (const gchar * const *) C.favs->pdata, C.favs->len);

    gchar *dir = g_path_get_dirname (C.fav_path);
    g_mkdir_with_parents (dir, 0700);
    g_key_file_save_to_file (kf, C.fav_path, NULL);

    g_free (dir);
    g_key_file_free (kf);
}

static gboolean
app_is_fav (GAppInfo *ai)
{
    return fav_index (g_app_info_get_id (ai)) >= 0;
}

/* ------------------------------------------------------------------ */
/* Linhas de aplicativos                                               */
/* ------------------------------------------------------------------ */

static guint
row_mask (GtkWidget *r)
{
    return GPOINTER_TO_UINT (g_object_get_data (G_OBJECT (r), "mask"));
}

static void
row_set_mask (GtkWidget *r, guint m)
{
    g_object_set_data (G_OBJECT (r), "mask", GUINT_TO_POINTER (m));
}

static GAppInfo *
row_app (GtkWidget *r)
{
    return g_object_get_data (G_OBJECT (r), "app");
}

static guint
compute_mask (GDesktopAppInfo *d)
{
    guint m = 0;
    const char *cats = g_desktop_app_info_get_categories (d);

    if (cats) {
        gchar **have = g_strsplit (cats, ";", -1);
        for (int c = CAT_UTIL; c < CAT_OTHER; c++) {
            gchar **want = g_strsplit (CATS[c].tokens, ";", -1);
            for (gchar **w = want; *w && !(m & (1u << c)); w++) {
                if (!**w) continue;
                for (gchar **h = have; *h; h++)
                    if (g_strcmp0 (*w, *h) == 0) { m |= 1u << c; break; }
            }
            g_strfreev (want);
        }
        g_strfreev (have);
    }
    if (!m)
        m |= 1u << CAT_OTHER;
    return m;
}

static void
row_refresh_fav (GtkWidget *row)
{
    gboolean fav = app_is_fav (row_app (row));
    guint m = row_mask (row);

    m = fav ? (m | (1u << CAT_FAV)) : (m & ~(1u << CAT_FAV));
    row_set_mask (row, m);
}

static GtkWidget *
build_row (GDesktopAppInfo *dai)
{
    GAppInfo *ai = G_APP_INFO (dai);
    GtkWidget *row = gtk_list_box_row_new ();
    GtkWidget *box = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 14);

    /* ícone: criado vazio e preenchido depois (icon_idle), para a lista
     * ser montada rápido; o tamanho já fica reservado */
    GtkWidget *img = gtk_image_new ();
    gtk_widget_set_size_request (img, C.icon_size, C.icon_size);
    gtk_image_set_pixel_size (GTK_IMAGE (img), C.icon_size);
    g_object_set_data (G_OBJECT (row), "icon", img);
    GIcon *gicon = g_app_info_get_icon (ai);
    if (gicon) g_object_set_data_full (G_OBJECT (row), "gicon", g_object_ref (gicon), g_object_unref);
    gtk_box_pack_start (GTK_BOX (box), img, FALSE, FALSE, 0);

    /* textos */
    const char *name = g_app_info_get_display_name (ai);
    const char *generic = g_desktop_app_info_get_generic_name (dai);
    const char *desc = g_app_info_get_description (ai);
    if (!desc || !*desc) desc = generic;

    GtkWidget *vb = gtk_box_new (GTK_ORIENTATION_VERTICAL, 1);
    gtk_widget_set_valign (vb, GTK_ALIGN_CENTER);

    GtkWidget *ln = gtk_label_new (name);
    gtk_widget_set_halign (ln, GTK_ALIGN_START);
    gtk_label_set_ellipsize (GTK_LABEL (ln), PANGO_ELLIPSIZE_END);
    gtk_style_context_add_class (gtk_widget_get_style_context (ln), "app-name");
    gtk_box_pack_start (GTK_BOX (vb), ln, FALSE, FALSE, 0);

    if (desc && *desc) {
        GtkWidget *ld = gtk_label_new (desc);
        gtk_widget_set_halign (ld, GTK_ALIGN_START);
        gtk_label_set_ellipsize (GTK_LABEL (ld), PANGO_ELLIPSIZE_END);
        gtk_style_context_add_class (gtk_widget_get_style_context (ld), "app-desc");
        gtk_box_pack_start (GTK_BOX (vb), ld, FALSE, FALSE, 0);
    }
    gtk_box_pack_start (GTK_BOX (box), vb, TRUE, TRUE, 0);

    gtk_container_add (GTK_CONTAINER (row), box);

    /* dados de busca */
    GString *hay = g_string_new (name);
    if (generic) g_string_append_printf (hay, " %s", generic);
    if (desc)    g_string_append_printf (hay, " %s", desc);
    const char * const *kw = g_desktop_app_info_get_keywords (dai);
    for (; kw && *kw; kw++) g_string_append_printf (hay, " %s", *kw);
    const char *exe = g_app_info_get_executable (ai);
    if (exe) g_string_append_printf (hay, " %s", exe);

    g_object_set_data_full (G_OBJECT (row), "app", g_object_ref (ai), g_object_unref);
    g_object_set_data_full (G_OBJECT (row), "name_f", fold (name), g_free);
    g_object_set_data_full (G_OBJECT (row), "hay", fold (hay->str), g_free);
    row_set_mask (row, compute_mask (dai));
    g_string_free (hay, TRUE);

    gtk_widget_show_all (row);
    row_refresh_fav (row);
    return row;
}

/* ------------------------------------------------------------------ */
/* Filtro e ordenação                                                  */
/* ------------------------------------------------------------------ */

static gboolean
filter_func (GtkListBoxRow *row, gpointer data)
{
    (void) data;
    if (C.query && C.query[0]) {
        const char *hay = g_object_get_data (G_OBJECT (row), "hay");
        return hay && strstr (hay, C.query) != NULL;
    }
    if (C.cur_cat == CAT_ALL)
        return TRUE;
    return (row_mask (GTK_WIDGET (row)) & (1u << C.cur_cat)) != 0;
}

static int
match_score (const char *name)
{
    if (!C.query || !C.query[0]) return 0;
    if (g_str_has_prefix (name, C.query)) return 0;
    if (strstr (name, C.query)) return 1;
    return 2;
}

static gint
sort_func (GtkListBoxRow *a, GtkListBoxRow *b, gpointer data)
{
    (void) data;
    const char *na = g_object_get_data (G_OBJECT (a), "name_f");
    const char *nb = g_object_get_data (G_OBJECT (b), "name_f");
    if (!C.query[0] && C.cur_cat == CAT_FAV) {
        int ia = fav_index (g_app_info_get_id (row_app (GTK_WIDGET (a))));
        int ib = fav_index (g_app_info_get_id (row_app (GTK_WIDGET (b))));
        if (ia != ib) return ia - ib;
    }
    int sa, sb;
    if (C.query && C.query[0]) {
        sa = GPOINTER_TO_INT (g_object_get_data (G_OBJECT (a), "score"));
        sb = GPOINTER_TO_INT (g_object_get_data (G_OBJECT (b), "score"));
    } else {
        sa = sb = 0;
    }
    if (sa != sb) return sa - sb;
    return g_strcmp0 (na, nb);
}

static void
score_cb (GtkWidget *row, gpointer data)
{
    (void) data;
    const char *n = g_object_get_data (G_OBJECT (row), "name_f");
    g_object_set_data (G_OBJECT (row), "score", GINT_TO_POINTER (match_score (n)));
}

static GtkListBoxRow *
first_visible (void)
{
    for (int i = 0;; i++) {
        GtkListBoxRow *r = gtk_list_box_get_row_at_index (GTK_LIST_BOX (C.list), i);
        if (!r) return NULL;
        if (gtk_widget_get_child_visible (GTK_WIDGET (r))) return r;
    }
}

static void
update_sidebar_visibility (void)
{
    guint seen = 0;
    for (int i = 0;; i++) {
        GtkListBoxRow *r = gtk_list_box_get_row_at_index (GTK_LIST_BOX (C.list), i);
        if (!r) break;
        seen |= row_mask (GTK_WIDGET (r));
    }
    for (int c = 0; c < N_CATS; c++) {
        gboolean show = (c == CAT_ALL || c == CAT_FAV) || (seen & (1u << c));
        gtk_widget_set_visible (C.cat_rows[c], show);
    }
}

static void
apply_filters_ex (gboolean reset_scroll)
{
    gboolean searching = C.query && C.query[0];
    gboolean special = searching || C.cur_cat == CAT_FAV;

    /* título da seção + mensagem de lista vazia */
    gtk_label_set_text (GTK_LABEL (C.title),
        searching ? "Resultados da busca"
                  : (C.cur_cat == CAT_ALL ? "Todos os aplicativos"
                                          : CATS[C.cur_cat].label));
    gtk_label_set_text (GTK_LABEL (C.placeholder),
        (!searching && C.cur_cat == CAT_FAV)
            ? "Nenhum favorito ainda.\nClique com o botão direito em um aplicativo para fixá-lo aqui."
            : "Nenhum aplicativo encontrado");

    /* a ordem alfabética só muda ao buscar ou ao entrar/sair de Favoritos */
    if (special || C.sort_special) {
        if (searching)
            gtk_container_foreach (GTK_CONTAINER (C.list), score_cb, NULL);
        gtk_list_box_invalidate_sort (GTK_LIST_BOX (C.list));
    }
    C.sort_special = special;
    gtk_list_box_invalidate_filter (GTK_LIST_BOX (C.list));

    if (reset_scroll)
        gtk_adjustment_set_value (C.list_vadj, 0);
}

static void
apply_filters (void)
{
    apply_filters_ex (TRUE);
}

static void
apply_query (void)
{
    char *q = fold (gtk_entry_get_text (GTK_ENTRY (C.entry)));
    g_strstrip (q);
    g_free (C.query);
    C.query = q;

    C.in_apply = TRUE;                   /* o handler da barra lateral não refiltra */
    if (C.query[0])
        gtk_list_box_unselect_all (GTK_LIST_BOX (C.sidebar));
    else
        gtk_list_box_select_row (GTK_LIST_BOX (C.sidebar),
                                 GTK_LIST_BOX_ROW (C.cat_rows[C.cur_cat]));
    C.in_apply = FALSE;
    apply_filters ();
}

/* ------------------------------------------------------------------ */
/* Lançamento                                                          */
/* ------------------------------------------------------------------ */

static void
launch_app (GAppInfo *ai)
{
    GError *err = NULL;
    GdkAppLaunchContext *ctx =
        gdk_display_get_app_launch_context (gdk_display_get_default ());

    if (!g_app_info_launch (ai, NULL, G_APP_LAUNCH_CONTEXT (ctx), &err)) {
        g_warning ("Falha ao iniciar %s: %s",
                   g_app_info_get_display_name (ai), err->message);
        g_error_free (err);
    }
    g_object_unref (ctx);
    hide_menu ();
}

static void
on_row_activated (GtkListBox *box, GtkListBoxRow *row, gpointer data)
{
    (void) box; (void) data;
    launch_app (row_app (GTK_WIDGET (row)));
}

/* só refiltra se o texto normalizado realmente mudou */
static void
sync_query (void)
{
    char *q = fold (gtk_entry_get_text (GTK_ENTRY (C.entry)));
    g_strstrip (q);
    gboolean same = (g_strcmp0 (q, C.query) == 0);
    g_free (q);
    if (!same) apply_query ();
}

static void
on_entry_activate (GtkEntry *e, gpointer data)
{
    (void) e; (void) data;
    sync_query ();   /* garante filtro atualizado antes do Enter */
    GtkListBoxRow *r = first_visible ();
    if (r) launch_app (row_app (GTK_WIDGET (r)));
}

/* ------------------------------------------------------------------ */
/* Menu de contexto (favoritar)                                        */
/* ------------------------------------------------------------------ */

static void
on_ctx_open (GtkMenuItem *it, gpointer row)
{
    (void) it;
    launch_app (row_app (GTK_WIDGET (row)));
}

static gboolean
app_installed (const char *id)
{
    for (int i = 0;; i++) {
        GtkListBoxRow *r = gtk_list_box_get_row_at_index (GTK_LIST_BOX (C.list), i);
        if (!r) return FALSE;
        if (g_strcmp0 (g_app_info_get_id (row_app (GTK_WIDGET (r))), id) == 0)
            return TRUE;
    }
}

/* índice do favorito vizinho (instalado) na direção dir, ou -1 */
static int
fav_neighbor (const char *id, int dir)
{
    int i = fav_index (id);
    if (i < 0) return -1;
    for (int j = i + dir; j >= 0 && j < (int) C.favs->len; j += dir)
        if (app_installed (g_ptr_array_index (C.favs, j)))
            return j;
    return -1;
}

static void
fav_move (GtkWidget *row, int dir)
{
    const char *id = g_app_info_get_id (row_app (row));
    int i = fav_index (id), j = fav_neighbor (id, dir);
    if (i < 0 || j < 0) return;

    gpointer tmp = C.favs->pdata[i];
    C.favs->pdata[i] = C.favs->pdata[j];
    C.favs->pdata[j] = tmp;

    favs_save ();
    gtk_list_box_invalidate_sort (GTK_LIST_BOX (C.list));
}

static void on_ctx_up   (GtkMenuItem *it, gpointer row) { (void) it; fav_move (GTK_WIDGET (row), -1); }
static void on_ctx_down (GtkMenuItem *it, gpointer row) { (void) it; fav_move (GTK_WIDGET (row), +1); }

static void
on_ctx_fav (GtkMenuItem *it, gpointer row)
{
    (void) it;
    GAppInfo *ai = row_app (GTK_WIDGET (row));
    const char *id = g_app_info_get_id (ai);
    if (!id) return;

    int idx = fav_index (id);
    if (idx >= 0)
        g_ptr_array_remove_index (C.favs, idx);
    else
        g_ptr_array_add (C.favs, g_strdup (id));

    row_refresh_fav (GTK_WIDGET (row));
    favs_save ();
    apply_filters_ex (FALSE);
}

static gboolean
after_menu_closed (gpointer menu)
{
    C.menu_open = FALSE;
    gtk_widget_destroy (GTK_WIDGET (menu));
    g_object_unref (menu);
    if (gtk_widget_get_visible (C.win) && !gtk_window_is_active (GTK_WINDOW (C.win)))
        hide_menu ();
    return G_SOURCE_REMOVE;
}

static void
on_ctx_deactivate (GtkMenuShell *menu, gpointer data)
{
    (void) data;
    g_timeout_add (200, after_menu_closed, g_object_ref (menu));
}

static gboolean
on_list_button (GtkWidget *w, GdkEventButton *ev, gpointer data)
{
    (void) w; (void) data;
    if (ev->type != GDK_BUTTON_PRESS || ev->button != 3)
        return FALSE;

    GtkListBoxRow *row = gtk_list_box_get_row_at_y (GTK_LIST_BOX (C.list), (gint) ev->y);
    if (!row) return FALSE;
    GAppInfo *ai = row_app (GTK_WIDGET (row));
    GtkWidget *menu = gtk_menu_new ();

    GtkWidget *open = gtk_menu_item_new_with_label ("Abrir");
    GtkWidget *fav  = gtk_menu_item_new_with_label (
        app_is_fav (ai) ? "Remover dos favoritos" : "Adicionar aos favoritos");
    g_signal_connect (open, "activate", G_CALLBACK (on_ctx_open), row);
    g_signal_connect (fav,  "activate", G_CALLBACK (on_ctx_fav),  row);
    gtk_menu_shell_append (GTK_MENU_SHELL (menu), open);

    /* na aba Favoritos: subir / descer na lista */
    if (app_is_fav (ai) && !C.query[0] && C.cur_cat == CAT_FAV) {
        const char *id = g_app_info_get_id (ai);
        GtkWidget *up   = gtk_menu_item_new_with_label ("Mover para cima");
        GtkWidget *down = gtk_menu_item_new_with_label ("Mover para baixo");
        gtk_widget_set_sensitive (up,   fav_neighbor (id, -1) >= 0);
        gtk_widget_set_sensitive (down, fav_neighbor (id, +1) >= 0);
        g_signal_connect (up,   "activate", G_CALLBACK (on_ctx_up),   row);
        g_signal_connect (down, "activate", G_CALLBACK (on_ctx_down), row);
        gtk_menu_shell_append (GTK_MENU_SHELL (menu), up);
        gtk_menu_shell_append (GTK_MENU_SHELL (menu), down);
        gtk_menu_shell_append (GTK_MENU_SHELL (menu), gtk_separator_menu_item_new ());
    }
    gtk_menu_shell_append (GTK_MENU_SHELL (menu), fav);
    g_signal_connect (menu, "deactivate", G_CALLBACK (on_ctx_deactivate), NULL);

    gtk_widget_show_all (menu);
    C.menu_open = TRUE;
    gtk_menu_popup_at_pointer (GTK_MENU (menu), (GdkEvent *) ev);
    return TRUE;
}

/* ------------------------------------------------------------------ */
/* Preenchimento da lista                                              */
/* ------------------------------------------------------------------ */

static void
destroy_child (GtkWidget *w, gpointer data)
{
    (void) data;
    gtk_widget_destroy (w);
}

static void
populate (gboolean force)
{
    /* lista dos aplicativos visíveis + assinatura para detectar mudanças */
    GList *all = g_app_info_get_all (), *shown = NULL;
    GChecksum *ck = g_checksum_new (G_CHECKSUM_MD5);

    for (GList *l = all; l; l = l->next) {
        GAppInfo *ai = l->data;
        if (!G_IS_DESKTOP_APP_INFO (ai) || !g_app_info_should_show (ai))
            continue;
        if (g_strcmp0 (g_app_info_get_id (ai), SELF_ID) == 0)
            continue;
        shown = g_list_prepend (shown, ai);
        g_checksum_update (ck, (const guchar *) (g_app_info_get_id (ai) ? g_app_info_get_id (ai) : ""), -1);
        g_checksum_update (ck, (const guchar *) g_app_info_get_display_name (ai), -1);
        const char *exe = g_app_info_get_executable (ai);
        if (exe) g_checksum_update (ck, (const guchar *) exe, -1);
    }
    shown = g_list_reverse (shown);
    char *sig = g_strdup (g_checksum_get_string (ck));
    g_checksum_free (ck);

    if (!force && g_strcmp0 (sig, C.apps_sig) == 0) {   /* nada mudou */
        g_free (sig);
        g_list_free (shown);
        g_list_free_full (all, g_object_unref);
        return;
    }
    g_free (C.apps_sig);
    C.apps_sig = sig;

    if (C.icon_src) { g_source_remove (C.icon_src); C.icon_src = 0; }

    /* monta sem filtro/ordenação (evita reordenar a cada inserção) */
    gtk_list_box_set_filter_func (GTK_LIST_BOX (C.list), NULL, NULL, NULL);
    gtk_list_box_set_sort_func (GTK_LIST_BOX (C.list), NULL, NULL, NULL);
    gtk_container_foreach (GTK_CONTAINER (C.list), destroy_child, NULL);

    for (GList *l = shown; l; l = l->next)
        gtk_list_box_insert (GTK_LIST_BOX (C.list),
                             build_row (G_DESKTOP_APP_INFO (l->data)), -1);

    g_list_free (shown);
    g_list_free_full (all, g_object_unref);

    gtk_list_box_set_filter_func (GTK_LIST_BOX (C.list), filter_func, NULL, NULL);
    gtk_list_box_set_sort_func (GTK_LIST_BOX (C.list), sort_func, NULL, NULL);
    C.sort_special = FALSE;

    update_sidebar_visibility ();
    apply_query ();

    /* ícones em lotes, em segundo plano */
    C.icon_next = 0;
    C.icon_src = g_idle_add_full (G_PRIORITY_LOW, icon_idle, NULL, NULL);
}

static gboolean
rebuild_cb (gpointer data)
{
    (void) data;
    C.rebuild_pending = FALSE;
    populate (FALSE);
    return G_SOURCE_REMOVE;
}

static void
on_apps_changed (GAppInfoMonitor *mon, gpointer data)
{
    (void) mon; (void) data;
    if (C.rebuild_pending) return;
    C.rebuild_pending = TRUE;
    g_timeout_add_seconds (1, rebuild_cb, NULL);
}

/* ------------------------------------------------------------------ */
/* Sidebar                                                             */
/* ------------------------------------------------------------------ */

static void
on_sidebar_selected (GtkListBox *box, GtkListBoxRow *row, gpointer data)
{
    (void) box; (void) data;
    if (!row || C.in_apply) return;

    C.cur_cat = GPOINTER_TO_INT (g_object_get_data (G_OBJECT (row), "cat"));
    if (C.query && C.query[0]) {
        gtk_entry_set_text (GTK_ENTRY (C.entry), "");
        apply_query ();
    } else {
        apply_filters ();
    }
}

static void
build_sidebar (void)
{
    for (int i = 0; i < N_CATS; i++) {
        GtkWidget *row = gtk_list_box_row_new ();
        GtkWidget *box = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 12);
        GtkWidget *img = CATS[i].icon
            ? gtk_image_new_from_icon_name (CATS[i].icon, GTK_ICON_SIZE_MENU)
            : gtk_image_new ();
        gtk_widget_set_size_request (img, 16, 16);
        GtkWidget *lbl = gtk_label_new (CATS[i].label);

        gtk_widget_set_halign (lbl, GTK_ALIGN_START);
        gtk_label_set_ellipsize (GTK_LABEL (lbl), PANGO_ELLIPSIZE_END);
        gtk_box_pack_start (GTK_BOX (box), img, FALSE, FALSE, 0);
        gtk_box_pack_start (GTK_BOX (box), lbl, TRUE, TRUE, 0);
        gtk_container_add (GTK_CONTAINER (row), box);
        g_object_set_data (G_OBJECT (row), "cat", GINT_TO_POINTER (i));
        gtk_widget_show_all (row);
        gtk_widget_set_no_show_all (row, TRUE);

        gtk_list_box_insert (GTK_LIST_BOX (C.sidebar), row, -1);
        C.cat_rows[i] = row;
    }
}

/* troca a categoria quando o mouse passa sobre ela (opção do config.ini) */
static gboolean
on_window_motion (GtkWidget *w, GdkEventMotion *e, gpointer data)
{
    (void) w; (void) data;
    if (!C.hover_cat || C.query[0])
        return FALSE;

    GdkWindow *gw = gtk_widget_get_window (C.win);
    GdkDevice *dev = gdk_event_get_device ((GdkEvent *) e);
    if (!gw || !dev) return FALSE;

    int px, py, lx, ly;
    gdk_window_get_device_position (gw, dev, &px, &py, NULL);
    if (!gtk_widget_translate_coordinates (C.win, C.sidebar, px, py, &lx, &ly))
        return FALSE;

    GtkAllocation a;
    gtk_widget_get_allocation (C.sidebar, &a);
    if (lx < 0 || lx >= a.width || ly < 0 || ly >= a.height)
        return FALSE;

    GtkListBoxRow *row = gtk_list_box_get_row_at_y (GTK_LIST_BOX (C.sidebar), ly);
    if (row && gtk_widget_get_visible (GTK_WIDGET (row)) &&
        row != gtk_list_box_get_selected_row (GTK_LIST_BOX (C.sidebar)))
        gtk_list_box_select_row (GTK_LIST_BOX (C.sidebar), row);
    return FALSE;
}

/* ------------------------------------------------------------------ */
/* Teclado / foco                                                      */
/* ------------------------------------------------------------------ */

static gboolean
on_key_press (GtkWidget *w, GdkEventKey *e, gpointer data)
{
    (void) w; (void) data;
    guint k = e->keyval;
    gboolean in_entry = gtk_widget_has_focus (C.entry);

    if (k == GDK_KEY_Escape) {
        if (gtk_entry_get_text_length (GTK_ENTRY (C.entry)) > 0) {
            gtk_entry_set_text (GTK_ENTRY (C.entry), "");
            apply_query ();
        } else {
            hide_menu ();
        }
        return TRUE;
    }

    if (in_entry && (k == GDK_KEY_Down || k == GDK_KEY_Up)) {
        GtkListBoxRow *r = first_visible ();
        if (r) gtk_widget_grab_focus (GTK_WIDGET (r));
        return TRUE;
    }

    if (!in_entry && k == GDK_KEY_Up) {
        GtkWidget *f = gtk_window_get_focus (GTK_WINDOW (C.win));
        if (f && GTK_IS_LIST_BOX_ROW (f) && gtk_widget_get_parent (f) == C.list &&
            GTK_LIST_BOX_ROW (f) == first_visible ()) {
            gtk_entry_grab_focus_without_selecting (GTK_ENTRY (C.entry));
            return TRUE;
        }
    }

    /* digitar em qualquer lugar vai para a busca */
    if (!in_entry && !(e->state & (GDK_CONTROL_MASK | GDK_MOD1_MASK)) &&
        k != GDK_KEY_space) {
        gunichar u = gdk_keyval_to_unicode (k);
        if (u && g_unichar_isprint (u))
            gtk_entry_grab_focus_without_selecting (GTK_ENTRY (C.entry));
    }
    return FALSE;
}

static void
on_active_changed (GObject *o, GParamSpec *p, gpointer data)
{
    (void) o; (void) p; (void) data;
    if (gtk_window_is_active (GTK_WINDOW (C.win)))
        C.was_active = TRUE;
    else if (C.was_active && !C.menu_open)
        hide_menu ();
}

/* ------------------------------------------------------------------ */
/* Janela: mostrar / esconder / posicionar                             */
/* ------------------------------------------------------------------ */

/* Retângulo do applet no painel (coordenadas da tela), enviado pelo plugin */
typedef struct { gboolean valid; int x, y, w, h; } Anchor;
static Anchor anchor;
static GApplication *the_app;

static char *
anchor_state_path (void)
{
    return g_build_filename (g_get_user_cache_dir (),
                             "xfce4-modern-menu", "anchor.ini", NULL);
}

static void
anchor_set (int x, int y, int w, int h)
{
    if (anchor.valid && anchor.x == x && anchor.y == y &&
        anchor.w == w && anchor.h == h)
        return;
    anchor.valid = (w > 0 && h > 0);
    anchor.x = x; anchor.y = y; anchor.w = w; anchor.h = h;
    if (!anchor.valid) return;

    /* guarda para o próximo início do processo */
    char *path = anchor_state_path ();
    char *dir = g_path_get_dirname (path);
    g_mkdir_with_parents (dir, 0700);
    GKeyFile *kf = g_key_file_new ();
    g_key_file_set_integer (kf, "Anchor", "x", x);
    g_key_file_set_integer (kf, "Anchor", "y", y);
    g_key_file_set_integer (kf, "Anchor", "w", w);
    g_key_file_set_integer (kf, "Anchor", "h", h);
    g_key_file_save_to_file (kf, path, NULL);
    g_key_file_free (kf);
    g_free (dir);
    g_free (path);
}

static void
anchor_load (void)
{
    if (anchor.valid) return;
    char *path = anchor_state_path ();
    GKeyFile *kf = g_key_file_new ();
    if (g_key_file_load_from_file (kf, path, G_KEY_FILE_NONE, NULL)) {
        anchor.x = g_key_file_get_integer (kf, "Anchor", "x", NULL);
        anchor.y = g_key_file_get_integer (kf, "Anchor", "y", NULL);
        anchor.w = g_key_file_get_integer (kf, "Anchor", "w", NULL);
        anchor.h = g_key_file_get_integer (kf, "Anchor", "h", NULL);
        anchor.valid = (anchor.w > 0 && anchor.h > 0);
    }
    g_key_file_free (kf);
    g_free (path);
}

static int
clampi (int v, int lo, int hi)
{
    if (v > hi) v = hi;
    if (v < lo) v = lo;
    return v;
}

static void
position_window (void)
{
    GdkDisplay *d = gdk_display_get_default ();
    int w = C.width, h = C.height, x, y, cx, cy;

    if (anchor.valid) {
        cx = anchor.x + anchor.w / 2;
        cy = anchor.y + anchor.h / 2;
    } else {
        GdkDevice *ptr = gdk_seat_get_pointer (gdk_display_get_default_seat (d));
        gdk_device_get_position (ptr, NULL, &cx, &cy);
    }

    GdkMonitor *m = gdk_display_get_monitor_at_point (d, cx, cy);
    if (!m) m = gdk_display_get_primary_monitor (d);
    if (!m) m = gdk_display_get_monitor (d, 0);

    GdkRectangle wa, mg;
    gdk_monitor_get_workarea (m, &wa);
    gdk_monitor_get_geometry (m, &mg);

    /* nunca maior que a área útil do monitor */
    if (w > wa.width)  w = wa.width;
    if (h > wa.height) h = wa.height;
    if (w != C.req_w || h != C.req_h) {      /* evita relayout a cada abertura */
        gtk_widget_set_size_request (C.root, w, h);
        C.req_w = w; C.req_h = h;
    }

    gboolean left = cx < mg.x + mg.width / 2;
    gboolean top  = cy < mg.y + mg.height / 2;

    if (anchor.valid) {
        int ax = anchor.x, ay = anchor.y, aw = anchor.w, ah = anchor.h;

        /* abre no mesmo canto em que o applet está */
        x = left ? ax : ax + aw - w;
        y = top  ? ay : ay + ah - h;
        x = clampi (x, wa.x, wa.x + wa.width  - w);
        y = clampi (y, wa.y, wa.y + wa.height - h);

        /* painel sem área reservada: não cobrir o próprio applet */
        if (x < ax + aw && x + w > ax && y < ay + ah && y + h > ay) {
            int dy = top  ? ay - mg.y : mg.y + mg.height - (ay + ah);
            int dx = left ? ax - mg.x : mg.x + mg.width  - (ax + aw);
            if (dy <= dx) y = top  ? ay + ah : ay - h;
            else          x = left ? ax + aw : ax - w;
            x = clampi (x, wa.x, wa.x + wa.width  - w);
            y = clampi (y, wa.y, wa.y + wa.height - h);
        }
    } else {
        /* sem applet: usa o canto da tela mais próximo do ponteiro */
        x = left ? wa.x : wa.x + wa.width - w;
        y = top  ? wa.y : wa.y + wa.height - h;
    }

    gtk_window_move (GTK_WINDOW (C.win), x, y);
}

static gboolean
reset_idle (gpointer data)
{
    (void) data;
    if (gtk_widget_get_visible (C.win))
        return G_SOURCE_REMOVE;
    if (!C.query[0] && C.cur_cat == default_cat () &&
        gtk_entry_get_text_length (GTK_ENTRY (C.entry)) == 0)
        return G_SOURCE_REMOVE;          /* nada mudou: não refiltra */

    C.cur_cat = default_cat ();
    gtk_entry_set_text (GTK_ENTRY (C.entry), "");
    apply_query ();
    return G_SOURCE_REMOVE;
}

static void
hide_menu (void)
{
    if (!gtk_widget_get_visible (C.win)) return;
    gtk_widget_hide (C.win);
    C.last_hide = g_get_monotonic_time ();
    C.was_active = FALSE;
    C.menu_open = FALSE;

    g_idle_add (reset_idle, NULL);   /* limpeza fora do caminho crítico */
}

static void refresh_avatar (void);

static void
show_menu (void)
{
    icons_finish_now ();            /* sem ícones em branco na primeira abertura */
    C.was_active = FALSE;
    position_window ();
    refresh_avatar ();
    gtk_window_present (GTK_WINDOW (C.win));
    gtk_widget_grab_focus (C.entry);
}

/* ------------------------------------------------------------------ */
/* Rodapé                                                              */
/* ------------------------------------------------------------------ */

static void
on_power_clicked (GtkButton *b, gpointer cmd)
{
    (void) b;
    run_command ((const char *) cmd);
    hide_menu ();
}

static GtkWidget *
power_button (const char *icon, const char *tip, const char *cmd, gboolean danger)
{
    GtkWidget *b = gtk_button_new_from_icon_name (icon, GTK_ICON_SIZE_MENU);
    GtkStyleContext *sc = gtk_widget_get_style_context (b);
    gtk_style_context_add_class (sc, "power");
    if (danger) gtk_style_context_add_class (sc, "danger");
    gtk_button_set_relief (GTK_BUTTON (b), GTK_RELIEF_NONE);
    gtk_widget_set_tooltip_text (b, tip);
    gtk_widget_set_can_focus (b, FALSE);
    g_signal_connect (b, "clicked", G_CALLBACK (on_power_clicked), (gpointer) cmd);
    return b;
}

/* foto do usuário: ~/.face, ~/.face.icon ou AccountsService */
static GtkWidget *
build_avatar (int size)
{
    gchar *paths[3];
    paths[0] = g_build_filename (g_get_home_dir (), ".face", NULL);
    paths[1] = g_build_filename (g_get_home_dir (), ".face.icon", NULL);
    paths[2] = g_build_filename ("/var/lib/AccountsService/icons", g_get_user_name (), NULL);

    GtkWidget *img = NULL;
    int scale = gdk_monitor_get_scale_factor (
        gdk_display_get_primary_monitor (gdk_display_get_default ())
        ? gdk_display_get_primary_monitor (gdk_display_get_default ())
        : gdk_display_get_monitor (gdk_display_get_default (), 0));
    if (scale < 1) scale = 1;

    for (int i = 0; i < 3 && !img; i++) {
        GdkPixbuf *pb = gdk_pixbuf_new_from_file (paths[i], NULL);
        if (!pb) continue;

        int w = gdk_pixbuf_get_width (pb), h = gdk_pixbuf_get_height (pb);
        int sq = MIN (w, h);
        GdkPixbuf *crop = gdk_pixbuf_new_subpixbuf (pb, (w - sq) / 2, (h - sq) / 2, sq, sq);
        GdkPixbuf *sc = gdk_pixbuf_scale_simple (crop, size * scale, size * scale,
                                                 GDK_INTERP_BILINEAR);
        if (sc) {
            int S = size * scale;
            cairo_surface_t *surf = cairo_image_surface_create (CAIRO_FORMAT_ARGB32, S, S);
            cairo_t *cr = cairo_create (surf);
            cairo_arc (cr, S / 2.0, S / 2.0, S / 2.0, 0, 2 * G_PI);
            cairo_clip (cr);
            gdk_cairo_set_source_pixbuf (cr, sc, 0, 0);
            cairo_paint (cr);
            cairo_destroy (cr);
            cairo_surface_set_device_scale (surf, scale, scale);
            img = gtk_image_new_from_surface (surf);
            cairo_surface_destroy (surf);
            g_object_unref (sc);
        }
        g_object_unref (crop);
        g_object_unref (pb);
    }
    for (int i = 0; i < 3; i++) g_free (paths[i]);

    if (!img) {
        img = gtk_image_new_from_icon_name ("avatar-default-symbolic", GTK_ICON_SIZE_DND);
        gtk_image_set_pixel_size (GTK_IMAGE (img), size - 12);
        gtk_widget_set_size_request (img, size, size);
        gtk_style_context_add_class (gtk_widget_get_style_context (img), "avatar-fallback");
    }
    return img;
}

/* A instância é residente: a foto precisa ser relida quando muda. */
static GtkWidget    *avatar_box;
static GFileMonitor *avatar_mon[3];
static guint         avatar_timer;

static void
refresh_avatar (void)
{
    if (!avatar_box) return;
    GList *old = gtk_container_get_children (GTK_CONTAINER (avatar_box));
    g_list_free_full (old, (GDestroyNotify) gtk_widget_destroy);

    GtkWidget *img = build_avatar (40);
    gtk_container_add (GTK_CONTAINER (avatar_box), img);
    gtk_widget_show (img);
}

static gboolean
on_avatar_timeout (gpointer data)
{
    (void) data;
    avatar_timer = 0;
    refresh_avatar ();
    return G_SOURCE_REMOVE;
}

/* espera a gravação terminar (vários eventos seguidos) antes de reler */
static void
on_avatar_changed (GFileMonitor *m, GFile *f, GFile *other,
                   GFileMonitorEvent ev, gpointer data)
{
    (void) m; (void) f; (void) other; (void) ev; (void) data;
    if (avatar_timer) g_source_remove (avatar_timer);
    avatar_timer = g_timeout_add (300, on_avatar_timeout, NULL);
}

static void
watch_avatar (void)
{
    gchar *paths[3];
    paths[0] = g_build_filename (g_get_home_dir (), ".face", NULL);
    paths[1] = g_build_filename (g_get_home_dir (), ".face.icon", NULL);
    paths[2] = g_build_filename ("/var/lib/AccountsService/icons", g_get_user_name (), NULL);

    for (int i = 0; i < 3; i++) {
        GFile *file = g_file_new_for_path (paths[i]);
        avatar_mon[i] = g_file_monitor_file (file, G_FILE_MONITOR_WATCH_MOVES, NULL, NULL);
        if (avatar_mon[i])
            g_signal_connect (avatar_mon[i], "changed",
                              G_CALLBACK (on_avatar_changed), NULL);
        g_object_unref (file);
        g_free (paths[i]);
    }
}

/* comando definido pelo usuário em ~/.config/xfce4-modern-menu/config.ini
 *   [Menu]
 *   user_manager=comando --com --argumentos
 */
static char *
user_manager_from_config (void)
{
    char *path = g_build_filename (g_get_user_config_dir (),
                                   "xfce4-modern-menu", "config.ini", NULL);
    GKeyFile *kf = g_key_file_new ();
    char *cmd = NULL;
    if (g_key_file_load_from_file (kf, path, G_KEY_FILE_NONE, NULL))
        cmd = g_key_file_get_string (kf, "Menu", "user_manager", NULL);
    g_key_file_free (kf);
    g_free (path);
    if (cmd && !*g_strstrip (cmd)) { g_free (cmd); cmd = NULL; }
    return cmd;
}

/* procura entre os aplicativos instalados algo que pareça o gerenciador */
static GAppInfo *
find_user_manager_app (void)
{
    char *needle = fold (USER_MANAGER);
    GAppInfo *found = NULL;
    GList *apps = g_app_info_get_all ();

    for (GList *l = apps; l && !found; l = l->next) {
        GAppInfo *ai = l->data;
        char *id   = fold (g_app_info_get_id (ai));
        char *exe  = fold (g_app_info_get_executable (ai));
        char *name = fold (g_app_info_get_display_name (ai));
        gboolean hit = strstr (id, needle) || strstr (exe, needle) ||
                       (strstr (name, "gerenciador") && strstr (name, "usuario"));
        if (hit) found = g_object_ref (ai);
        g_free (id); g_free (exe); g_free (name);
    }
    g_list_free_full (apps, g_object_unref);
    g_free (needle);
    return found;
}

static void
show_user_manager_missing (void)
{
    GtkWidget *d = gtk_message_dialog_new (NULL, GTK_DIALOG_MODAL,
        GTK_MESSAGE_WARNING, GTK_BUTTONS_CLOSE,
        "Gerenciador de usuário não encontrado");
    gtk_message_dialog_format_secondary_text (GTK_MESSAGE_DIALOG (d),
        "Não consegui localizar \"%s\".\n\n"
        "Defina o comando em\n%s/xfce4-modern-menu/config.ini\n\n"
        "[Menu]\nuser_manager=comando",
        USER_MANAGER, g_get_user_config_dir ());
    gtk_dialog_run (GTK_DIALOG (d));
    gtk_widget_destroy (d);
}

static void
on_user_clicked (GtkButton *b, gpointer data)
{
    (void) b; (void) data;

    /* 1) comando definido no config.ini */
    char *cmd = user_manager_from_config ();
    if (cmd) {
        GError *err = NULL;
        if (g_spawn_command_line_async (cmd, &err)) {
            g_free (cmd);
            hide_menu ();
            return;
        }
        g_warning ("user_manager '%s': %s", cmd, err->message);
        g_error_free (err);
        g_free (cmd);
    }

    /* 2) arquivo .desktop com o ID exato */
    char *desktop_id = g_strconcat (USER_MANAGER, ".desktop", NULL);
    GDesktopAppInfo *d = g_desktop_app_info_new (desktop_id);
    g_free (desktop_id);
    if (d) {
        launch_app (G_APP_INFO (d));
        g_object_unref (d);
        return;
    }

    /* 3) executável no PATH */
    char *exe = g_find_program_in_path (USER_MANAGER);
    if (exe) {
        GError *err = NULL;
        gboolean ok = g_spawn_command_line_async (exe, &err);
        if (!ok) { g_warning ("%s: %s", exe, err->message); g_error_free (err); }
        g_free (exe);
        if (ok) { hide_menu (); return; }
    }

    /* 4) busca entre os aplicativos instalados */
    GAppInfo *ai = find_user_manager_app ();
    if (ai) {
        launch_app (ai);
        g_object_unref (ai);
        return;
    }

    hide_menu ();
    show_user_manager_missing ();
}

static GtkWidget *
build_footer (void)
{
    GtkWidget *bar = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 4);
    gtk_style_context_add_class (gtk_widget_get_style_context (bar), "menu-footer");

    /* foto + nome formam um botão que abre o gerenciador de usuário */
    GtkWidget *ubtn = gtk_button_new ();
    gtk_button_set_relief (GTK_BUTTON (ubtn), GTK_RELIEF_NONE);
    gtk_widget_set_can_focus (ubtn, FALSE);
    gtk_widget_set_tooltip_text (ubtn, "Gerenciar usuário");
    gtk_style_context_add_class (gtk_widget_get_style_context (ubtn), "user-btn");
    g_signal_connect (ubtn, "clicked", G_CALLBACK (on_user_clicked), NULL);

    GtkWidget *uhb = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 10);
    avatar_box = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_box_pack_start (GTK_BOX (uhb), avatar_box, FALSE, FALSE, 0);
    refresh_avatar ();
    watch_avatar ();
    gtk_container_add (GTK_CONTAINER (ubtn), uhb);
    gtk_box_pack_start (GTK_BOX (bar), ubtn, FALSE, FALSE, 0);

    const char *real = g_get_real_name ();
    if (!real || !*real || g_strcmp0 (real, "Unknown") == 0)
        real = g_get_user_name ();
    GtkWidget *name = gtk_label_new (real);
    gtk_style_context_add_class (gtk_widget_get_style_context (name), "user-name");
    gtk_label_set_ellipsize (GTK_LABEL (name), PANGO_ELLIPSIZE_END);
    gtk_box_pack_start (GTK_BOX (uhb), name, FALSE, FALSE, 0);

    /* pack_end: o primeiro inserido fica mais à direita */
    gtk_box_pack_end (GTK_BOX (bar), power_button ("system-shutdown-symbolic",    "Desligar…",      "xfce4-session-logout", TRUE),  FALSE, FALSE, 0);
    gtk_box_pack_end (GTK_BOX (bar), power_button ("system-lock-screen-symbolic", "Bloquear tela",  "xflock4",              FALSE), FALSE, FALSE, 0);
    gtk_box_pack_end (GTK_BOX (bar), power_button ("preferences-system-symbolic", "Configurações",  "xfce4-settings-manager", FALSE), FALSE, FALSE, 0);
    return bar;
}

/* ------------------------------------------------------------------ */
/* CSS                                                                 */
/* ------------------------------------------------------------------ */

static const char *CSS =
".menu-window { background-color: @theme_bg_color; }"
".menu-root {"
"  background-color: @theme_bg_color;"
"  border: 1px solid alpha(@theme_fg_color, 0.15);"
"  border-radius: 0;"
"}"
".menu-header { padding: 14px 14px 12px 14px; }"
"entry.search {"
"  min-height: 22px; padding: 8px 12px; border-radius: 0;"
"  background-image: none; background-color: alpha(@theme_fg_color, 0.07);"
"  border: 1px solid transparent; box-shadow: none;"
"}"
"entry.search:focus {"
"  border-color: @theme_selected_bg_color;"
"  background-color: alpha(@theme_fg_color, 0.04);"
"}"
".sidebar-scroll { padding: 0 0 0 0; }"
".sidebar, .apps { background: transparent; }"
".sidebar row {"
"  padding: 9px 14px; margin: 0; border-radius: 0;"
"  color: alpha(@theme_fg_color, 0.85); outline: none;"
"}"
".sidebar row:hover { background-color: alpha(@theme_fg_color, 0.07); }"
".sidebar row:selected {"
"  background-color: @theme_selected_bg_color; color: @theme_selected_fg_color;"
"}"
".divider { background-color: alpha(@theme_fg_color, 0.10); min-width: 1px; }"
".section-title {"
"  font-size: 85%; font-weight: 700; letter-spacing: 1px;"
"  color: alpha(@theme_fg_color, 0.55); padding: 2px 16px 8px 16px;"
"}"
".apps row { padding: 7px 14px; margin: 0; border-radius: 0; outline: none; }"
".apps row:hover { background-color: alpha(@theme_fg_color, 0.06); }"
".apps row:focus { background-color: alpha(@theme_fg_color, 0.06); }"
".app-name { font-weight: 600; }"
".app-desc { font-size: 85%; color: alpha(@theme_fg_color, 0.58); }"
".placeholder { color: alpha(@theme_fg_color, 0.5); padding: 40px; }"
".menu-footer {"
"  border-top: 1px solid alpha(@theme_fg_color, 0.12);"
"  background-color: alpha(@theme_fg_color, 0.04);"
"  border-radius: 0; padding: 10px 14px;"
"}"
".avatar-fallback { border-radius: 999px; background-color: alpha(@theme_selected_bg_color, 0.25); }"
".user-name { font-weight: 600; }"
"button.user-btn {"
"  padding: 4px 12px 4px 4px; min-width: 0; min-height: 0; border-radius: 0;"
"  border: 1px solid transparent; background-image: none;"
"  background-color: transparent; box-shadow: none;"
"}"
"button.user-btn:hover { background-color: alpha(@theme_fg_color, 0.10); }"
"button.power {"
"  padding: 8px; min-width: 0; min-height: 0; border-radius: 0;"
"  border: 1px solid transparent; background-image: none;"
"  background-color: transparent; box-shadow: none;"
"  color: alpha(@theme_fg_color, 0.8);"
"}"
"button.power:hover { background-color: alpha(@theme_fg_color, 0.10); color: @theme_fg_color; }"
"button.power.danger:hover { background-color: #e5484d; color: #ffffff; }"
;

/* ------------------------------------------------------------------ */
/* Construção da UI                                                    */
/* ------------------------------------------------------------------ */

static void
build_ui (void)
{
    GdkScreen *screen = gdk_screen_get_default ();
    load_appearance ();

    GtkCssProvider *prov = gtk_css_provider_new ();
    gtk_css_provider_load_from_data (prov, CSS, -1, NULL);
    gtk_style_context_add_provider_for_screen (screen, GTK_STYLE_PROVIDER (prov),
                                               GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
    g_object_unref (prov);

    C.win = gtk_window_new (GTK_WINDOW_TOPLEVEL);
    gtk_window_set_title (GTK_WINDOW (C.win), "Menu de aplicativos");
    gtk_window_set_decorated (GTK_WINDOW (C.win), FALSE);
    gtk_window_set_resizable (GTK_WINDOW (C.win), FALSE);
    gtk_window_set_skip_taskbar_hint (GTK_WINDOW (C.win), TRUE);
    gtk_window_set_skip_pager_hint (GTK_WINDOW (C.win), TRUE);
    gtk_window_set_keep_above (GTK_WINDOW (C.win), TRUE);
    gtk_window_set_type_hint (GTK_WINDOW (C.win), GDK_WINDOW_TYPE_HINT_DIALOG);
    gtk_style_context_add_class (gtk_widget_get_style_context (C.win), "menu-window");

    /* raiz com margem para a sombra */
    GtkWidget *root = gtk_box_new (GTK_ORIENTATION_VERTICAL, 0);
    gtk_style_context_add_class (gtk_widget_get_style_context (root), "menu-root");
    gtk_widget_set_margin_start  (root, SHADOW);
    gtk_widget_set_margin_end    (root, SHADOW);
    gtk_widget_set_margin_top    (root, SHADOW);
    gtk_widget_set_margin_bottom (root, SHADOW);
    gtk_container_add (GTK_CONTAINER (C.win), root);
    C.root = root;

    /* cabeçalho: busca */
    GtkWidget *header = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_style_context_add_class (gtk_widget_get_style_context (header), "menu-header");
    C.entry = gtk_search_entry_new ();
    gtk_style_context_add_class (gtk_widget_get_style_context (C.entry), "search");
    gtk_entry_set_placeholder_text (GTK_ENTRY (C.entry), "Pesquisar aplicativos…");
    gtk_box_pack_start (GTK_BOX (header), C.entry, TRUE, TRUE, 0);
    gtk_box_pack_start (GTK_BOX (root), header, FALSE, FALSE, 0);

    /* corpo */
    GtkWidget *body = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_box_pack_start (GTK_BOX (root), body, TRUE, TRUE, 0);

    C.sidebar = gtk_list_box_new ();
    gtk_list_box_set_selection_mode (GTK_LIST_BOX (C.sidebar), GTK_SELECTION_BROWSE);
    gtk_style_context_add_class (gtk_widget_get_style_context (C.sidebar), "sidebar");
    build_sidebar ();

    GtkWidget *sb_scroll = gtk_scrolled_window_new (NULL, NULL);
    gtk_scrolled_window_set_policy (GTK_SCROLLED_WINDOW (sb_scroll),
                                    GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_style_context_add_class (gtk_widget_get_style_context (sb_scroll), "sidebar-scroll");
    C.sb_scroll = sb_scroll;
    gtk_container_add (GTK_CONTAINER (sb_scroll), C.sidebar);
    gtk_box_pack_start (GTK_BOX (body), sb_scroll, FALSE, FALSE, 0);

    GtkWidget *div = gtk_box_new (GTK_ORIENTATION_VERTICAL, 0);
    gtk_style_context_add_class (gtk_widget_get_style_context (div), "divider");
    gtk_box_pack_start (GTK_BOX (body), div, FALSE, FALSE, 0);

    /* coluna da direita: título + lista */
    GtkWidget *right = gtk_box_new (GTK_ORIENTATION_VERTICAL, 0);
    gtk_box_pack_start (GTK_BOX (body), right, TRUE, TRUE, 0);

    C.title = gtk_label_new ("");
    gtk_widget_set_halign (C.title, GTK_ALIGN_START);
    gtk_widget_set_margin_top (C.title, 2);
    gtk_style_context_add_class (gtk_widget_get_style_context (C.title), "section-title");
    gtk_box_pack_start (GTK_BOX (right), C.title, FALSE, FALSE, 0);

    C.list = gtk_list_box_new ();
    gtk_list_box_set_selection_mode (GTK_LIST_BOX (C.list), GTK_SELECTION_NONE);
    gtk_list_box_set_activate_on_single_click (GTK_LIST_BOX (C.list), TRUE);
    gtk_style_context_add_class (gtk_widget_get_style_context (C.list), "apps");
    gtk_list_box_set_filter_func (GTK_LIST_BOX (C.list), filter_func, NULL, NULL);
    gtk_list_box_set_sort_func (GTK_LIST_BOX (C.list), sort_func, NULL, NULL);

    C.placeholder = gtk_label_new ("");
    gtk_label_set_justify (GTK_LABEL (C.placeholder), GTK_JUSTIFY_CENTER);
    gtk_label_set_line_wrap (GTK_LABEL (C.placeholder), TRUE);
    gtk_style_context_add_class (gtk_widget_get_style_context (C.placeholder), "placeholder");
    gtk_widget_show (C.placeholder);
    gtk_list_box_set_placeholder (GTK_LIST_BOX (C.list), C.placeholder);

    GtkWidget *scroll = gtk_scrolled_window_new (NULL, NULL);
    gtk_scrolled_window_set_policy (GTK_SCROLLED_WINDOW (scroll),
                                    GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    C.list_vadj = gtk_scrolled_window_get_vadjustment (GTK_SCROLLED_WINDOW (scroll));
    gtk_list_box_set_adjustment (GTK_LIST_BOX (C.list), C.list_vadj);
    gtk_container_add (GTK_CONTAINER (scroll), C.list);
    gtk_box_pack_start (GTK_BOX (right), scroll, TRUE, TRUE, 0);

    gtk_box_pack_start (GTK_BOX (root), build_footer (), FALSE, FALSE, 0);

    /* sinais */
    g_signal_connect (C.entry, "search-changed", G_CALLBACK (sync_query), NULL);
    g_signal_connect (C.entry, "activate", G_CALLBACK (on_entry_activate), NULL);
    g_signal_connect (C.sidebar, "row-selected", G_CALLBACK (on_sidebar_selected), NULL);
    g_signal_connect (C.list, "row-activated", G_CALLBACK (on_row_activated), NULL);
    g_signal_connect (C.list, "button-press-event", G_CALLBACK (on_list_button), NULL);
    g_signal_connect (C.win, "key-press-event", G_CALLBACK (on_key_press), NULL);
    gtk_widget_add_events (C.win, GDK_POINTER_MOTION_MASK);
    g_signal_connect (C.win, "motion-notify-event", G_CALLBACK (on_window_motion), NULL);
    g_signal_connect (C.win, "notify::is-active", G_CALLBACK (on_active_changed), NULL);
    g_signal_connect (C.win, "delete-event", G_CALLBACK (gtk_widget_hide_on_delete), NULL);

    gtk_widget_show_all (root);
    gtk_widget_realize (C.win);

    g_signal_connect (g_app_info_monitor_get (), "changed",
                      G_CALLBACK (on_apps_changed), NULL);

    C.dyn_css = gtk_css_provider_new ();
    gtk_style_context_add_provider_for_screen (screen, GTK_STYLE_PROVIDER (C.dyn_css),
                                               GTK_STYLE_PROVIDER_PRIORITY_APPLICATION + 1);
    apply_appearance ();

    C.query = g_strdup ("");
    C.cur_cat = default_cat ();
    populate (TRUE);
}

/* ------------------------------------------------------------------ */
/* main                                                                */
/* ------------------------------------------------------------------ */

static void
ensure_ui (void)
{
    if (C.win) return;
    g_application_hold (the_app);        /* permanece residente */
    gtk_init (NULL, NULL);               /* GTK só é iniciado no processo residente */
    anchor_load ();
    favs_load ();
    build_ui ();
}

static void
toggle_menu (void)
{
    if (gtk_widget_get_visible (C.win)) {
        hide_menu ();                    /* alterna */
    } else if (g_get_monotonic_time () - C.last_hide < 400 * 1000) {
        /* o clique no painel acabou de tirar o foco e fechar o menu */
        return;
    } else {
        show_menu ();
    }
}

static void
on_activate (GApplication *app, gpointer data)
{
    (void) app; (void) data;
    ensure_ui ();
    if (daemon_start) {                  /* pré-carregado: fica escondido */
        daemon_start = FALSE;
        return;
    }
    toggle_menu ();
}

/* ação "anchor": só atualiza a posição do applet */
static void
on_action_anchor (GSimpleAction *a, GVariant *p, gpointer data)
{
    (void) a; (void) data;
    int x, y, w, h;
    g_variant_get (p, "(iiii)", &x, &y, &w, &h);
    anchor_set (x, y, w, h);
}

/* ação "toggle": atualiza a posição e abre/fecha o menu */
static void
on_action_toggle (GSimpleAction *a, GVariant *p, gpointer data)
{
    (void) a; (void) data;
    int x, y, w, h;
    g_variant_get (p, "(iiii)", &x, &y, &w, &h);
    anchor_set (x, y, w, h);
    ensure_ui ();
    toggle_menu ();
}

/* ação "reload": relê as opções de aparência do config.ini */
static void
on_action_reload (GSimpleAction *a, GVariant *p, gpointer data)
{
    (void) a; (void) p; (void) data;
    if (!C.win) return;                 /* ainda não construído: lerá ao iniciar */
    load_appearance ();
    apply_appearance ();
}

static const GActionEntry ACTIONS[] = {
    { "reload", on_action_reload, NULL, NULL, NULL, {0} },
    { "anchor", on_action_anchor, "(iiii)", NULL, NULL, {0} },
    { "toggle", on_action_toggle, "(iiii)", NULL, NULL, {0} },
};

int
main (int argc, char **argv)
{
    gboolean have_anchor = FALSE;
    int ax = 0, ay = 0, aw = 0, ah = 0;

    int j = 1;
    for (int i = 1; i < argc; i++) {
        if (g_strcmp0 (argv[i], "--daemon") == 0) {
            daemon_start = TRUE;
        } else if (g_strcmp0 (argv[i], "--version") == 0) {
            g_print ("xfce4-modern-menu %s\n", MENU_VERSION);
            return 0;
        } else if (g_str_has_prefix (argv[i], "--anchor=")) {
            have_anchor = (sscanf (argv[i] + 9, "%d,%d,%d,%d",
                                   &ax, &ay, &aw, &ah) == 4);
        } else {
            argv[j++] = argv[i];
        }
    }
    argc = j;
    argv[argc] = NULL;

    the_app = g_application_new (APP_ID, APP_FLAGS);
    g_signal_connect (the_app, "activate", G_CALLBACK (on_activate), NULL);
    g_action_map_add_action_entries (G_ACTION_MAP (the_app), ACTIONS,
                                     G_N_ELEMENTS (ACTIONS), NULL);

    if (daemon_start || have_anchor) {
        g_application_register (the_app, NULL, NULL);
        if (g_application_get_is_remote (the_app)) {
            /* já existe uma instância residente */
            if (have_anchor && !daemon_start) {
                g_action_group_activate_action (G_ACTION_GROUP (the_app), "toggle",
                                                g_variant_new ("(iiii)", ax, ay, aw, ah));
                GDBusConnection *c = g_application_get_dbus_connection (the_app);
                if (c) g_dbus_connection_flush_sync (c, NULL, NULL);
            }
            g_object_unref (the_app);
            return 0;
        }
        if (have_anchor)
            anchor_set (ax, ay, aw, ah);
    }

    int status = g_application_run (the_app, argc, argv);
    g_object_unref (the_app);
    return status;
}
