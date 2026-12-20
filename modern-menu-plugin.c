#include <gtk/gtk.h>
#include <gdk/gdkkeysyms.h>
#include <libxfce4panel/libxfce4panel.h>
#include <string.h>

#ifndef MENU_VERSION
#define MENU_VERSION "1.2"
#endif

#define APP_ID      "org.xfce.ModernMenu"
#define APP_PATH    "/org/xfce/ModernMenu"
#define MENU_CMD    "xfce4-modern-menu"
#define MENU_ICON   "start-here"
#define KB_CHANNEL  "xfce4-keyboard-shortcuts"
#define DEFAULT_SHORTCUT "Super_L"   /* tecla Super (esquerda) */

typedef struct {
    XfcePanelPlugin *plugin;
    GtkWidget *button;
    GtkWidget *image;
    GtkWidget *dialog;
    guint      push_src;
    guint      reload_src;
    int        pushes;
} MenuPlugin;

/* ------------------------------------------------------------------ */
/* Utilidades                                                          */
/* ------------------------------------------------------------------ */

static void
spawn (const char *cmd)
{
    GError *err = NULL;
    if (!g_spawn_command_line_async (cmd, &err)) {
        g_warning ("modern-menu: falha ao executar '%s': %s", cmd, err->message);
        g_error_free (err);
    }
}

/* posição do botão em coordenadas da tela */
static gboolean
get_anchor (MenuPlugin *mp, int *x, int *y, int *w, int *h)
{
    GdkWindow *gw = gtk_widget_get_window (mp->button);
    if (!gw || !gtk_widget_get_mapped (mp->button))
        return FALSE;

    int ox = 0, oy = 0;
    gdk_window_get_origin (gw, &ox, &oy);

    GtkAllocation a;
    gtk_widget_get_allocation (mp->button, &a);
    *x = ox + a.x;
    *y = oy + a.y;
    *w = a.width;
    *h = a.height;
    return a.width > 1 && a.height > 1;
}

/* ------------------------------------------------------------------ */
/* D-Bus: fala com o menu residente                                    */
/* ------------------------------------------------------------------ */

static void
call_done (GObject *src, GAsyncResult *res, gpointer data)
{
    char *fallback = data;
    GError *err = NULL;
    GVariant *r = g_dbus_connection_call_finish (G_DBUS_CONNECTION (src), res, &err);

    if (r) g_variant_unref (r);
    if (err) {
        if (fallback) spawn (fallback);   /* menu não está rodando: inicia */
        g_error_free (err);
    }
    g_free (fallback);
}

static void
send_action (const char *action, int x, int y, int w, int h, char *fallback)
{
    GDBusConnection *c = g_bus_get_sync (G_BUS_TYPE_SESSION, NULL, NULL);
    if (!c) {
        if (fallback) spawn (fallback);
        g_free (fallback);
        return;
    }

    GVariantBuilder av, pd;
    g_variant_builder_init (&av, G_VARIANT_TYPE ("av"));
    g_variant_builder_add (&av, "v", g_variant_new ("(iiii)", x, y, w, h));
    g_variant_builder_init (&pd, G_VARIANT_TYPE ("a{sv}"));

    g_dbus_connection_call (c, APP_ID, APP_PATH, "org.gtk.Actions", "Activate",
                            g_variant_new ("(sava{sv})", action, &av, &pd),
                            NULL, G_DBUS_CALL_FLAGS_NONE, 2000, NULL,
                            call_done, fallback);
    g_object_unref (c);
}

static gboolean
push_cb (gpointer data)
{
    MenuPlugin *mp = data;
    int x, y, w, h;

    mp->push_src = 0;
    if (get_anchor (mp, &x, &y, &w, &h))
        send_action ("anchor", x, y, w, h, NULL);

    /* o painel termina de se posicionar depois do início: repete uma vez */
    if (++mp->pushes == 1) {
        mp->push_src = g_timeout_add (4000, push_cb, mp);
    }
    return G_SOURCE_REMOVE;
}

static void
schedule_push (MenuPlugin *mp, guint delay_ms)
{
    if (mp->push_src) g_source_remove (mp->push_src);
    mp->push_src = g_timeout_add (delay_ms, push_cb, mp);
}

static void
on_button_clicked (GtkButton *b, MenuPlugin *mp)
{
    (void) b;
    int x, y, w, h;

    if (get_anchor (mp, &x, &y, &w, &h)) {
        char *fb = g_strdup_printf (MENU_CMD " --anchor=%d,%d,%d,%d", x, y, w, h);
        send_action ("toggle", x, y, w, h, fb);
    } else {
        spawn (MENU_CMD);
    }
}

static void
on_button_allocate (GtkWidget *w, GdkRectangle *a, MenuPlugin *mp)
{
    (void) w; (void) a;
    schedule_push (mp, 500);
}

static void
on_position_changed (XfcePanelPlugin *p, gint pos, MenuPlugin *mp)
{
    (void) p; (void) pos;
    schedule_push (mp, 500);
}

/* ------------------------------------------------------------------ */
/* Configuração: ~/.config/xfce4-modern-menu/config.ini                */
/* ------------------------------------------------------------------ */

static char *
cfg_path (void)
{
    return g_build_filename (g_get_user_config_dir (),
                             "xfce4-modern-menu", "config.ini", NULL);
}

static char *
cfg_load_shortcut (void)
{
    char *path = cfg_path ();
    GKeyFile *kf = g_key_file_new ();
    char *v = NULL;
    if (g_key_file_load_from_file (kf, path, G_KEY_FILE_NONE, NULL))
        v = g_key_file_get_string (kf, "Menu", "shortcut", NULL);
    g_key_file_free (kf);
    g_free (path);
    if (v && !*v) { g_free (v); v = NULL; }
    return v;
}

/* o atalho já foi configurado alguma vez (inclusive "nenhum")? */
static gboolean
cfg_shortcut_configured (void)
{
    char *path = cfg_path ();
    GKeyFile *kf = g_key_file_new ();
    gboolean has = g_key_file_load_from_file (kf, path, G_KEY_FILE_NONE, NULL) &&
                   g_key_file_has_key (kf, "Menu", "shortcut", NULL);
    g_key_file_free (kf);
    g_free (path);
    return has;
}

static void
cfg_save_shortcut (const char *accel)
{
    char *path = cfg_path ();
    char *dir = g_path_get_dirname (path);
    GKeyFile *kf = g_key_file_new ();

    g_mkdir_with_parents (dir, 0700);
    g_key_file_load_from_file (kf, path, G_KEY_FILE_KEEP_COMMENTS, NULL);
    /* chave vazia = o usuário removeu o atalho de propósito */
    g_key_file_set_string (kf, "Menu", "shortcut", accel ? accel : "");
    g_key_file_save_to_file (kf, path, NULL);

    g_key_file_free (kf);
    g_free (dir);
    g_free (path);
}

static int
cfg_get_int (const char *key, int def)
{
    char *path = cfg_path ();
    GKeyFile *kf = g_key_file_new ();
    int v = def;
    if (g_key_file_load_from_file (kf, path, G_KEY_FILE_NONE, NULL)) {
        GError *e = NULL;
        int t = g_key_file_get_integer (kf, "Appearance", key, &e);
        if (e) g_error_free (e); else v = t;
    }
    g_key_file_free (kf);
    g_free (path);
    return v;
}

static void
cfg_set_int (const char *key, int value)
{
    char *path = cfg_path ();
    char *dir = g_path_get_dirname (path);
    GKeyFile *kf = g_key_file_new ();

    g_mkdir_with_parents (dir, 0700);
    g_key_file_load_from_file (kf, path, G_KEY_FILE_KEEP_COMMENTS, NULL);
    g_key_file_set_integer (kf, "Appearance", key, value);
    g_key_file_save_to_file (kf, path, NULL);

    g_key_file_free (kf);
    g_free (dir);
    g_free (path);
}

static gboolean
cfg_get_bool (const char *key, gboolean def)
{
    char *path = cfg_path ();
    GKeyFile *kf = g_key_file_new ();
    gboolean v = def;
    if (g_key_file_load_from_file (kf, path, G_KEY_FILE_NONE, NULL)) {
        GError *e = NULL;
        gboolean t = g_key_file_get_boolean (kf, "Menu", key, &e);
        if (e) g_error_free (e); else v = t;
    }
    g_key_file_free (kf);
    g_free (path);
    return v;
}

static void
cfg_set_bool (const char *key, gboolean value)
{
    char *path = cfg_path ();
    char *dir = g_path_get_dirname (path);
    GKeyFile *kf = g_key_file_new ();

    g_mkdir_with_parents (dir, 0700);
    g_key_file_load_from_file (kf, path, G_KEY_FILE_KEEP_COMMENTS, NULL);
    g_key_file_set_boolean (kf, "Menu", key, value);
    g_key_file_save_to_file (kf, path, NULL);

    g_key_file_free (kf);
    g_free (dir);
    g_free (path);
}

/* pede ao menu residente que releia as opções de aparência */
static gboolean
reload_cb (gpointer data)
{
    MenuPlugin *mp = data;
    mp->reload_src = 0;

    GDBusConnection *c = g_bus_get_sync (G_BUS_TYPE_SESSION, NULL, NULL);
    if (!c) return G_SOURCE_REMOVE;

    GVariantBuilder av, pd;
    g_variant_builder_init (&av, G_VARIANT_TYPE ("av"));
    g_variant_builder_init (&pd, G_VARIANT_TYPE ("a{sv}"));
    g_dbus_connection_call (c, APP_ID, APP_PATH, "org.gtk.Actions", "Activate",
                            g_variant_new ("(sava{sv})", "reload", &av, &pd),
                            NULL, G_DBUS_CALL_FLAGS_NONE, 2000, NULL, call_done, NULL);
    g_object_unref (c);
    return G_SOURCE_REMOVE;
}

static void
schedule_reload (MenuPlugin *mp)
{
    if (mp->reload_src) g_source_remove (mp->reload_src);
    mp->reload_src = g_timeout_add (250, reload_cb, mp);
}

/* opções de aparência */
typedef struct { const char *key, *label; int def, lo, hi, step; } Opt;
static const Opt OPTS[] = {
    { "width",         "Largura da janela (px)",       720,  400, 1600, 10 },
    { "height",        "Altura da janela (px)",        560,  300, 1400, 10 },
    { "sidebar_width", "Largura da barra lateral (px)",200,  120,  360, 10 },
    { "icon_size",     "Tamanho dos ícones (px)",      36,    16,   64,  2 },
    { "font_scale",    "Tamanho do texto (%)",         100,   70,  160,  5 },
};
#define N_OPTS ((int) G_N_ELEMENTS (OPTS))

/* ------------------------------------------------------------------ */
/* Atalho de teclado via xfconf (mesmo local do painel de Teclado)     */
/* ------------------------------------------------------------------ */

static gboolean
run_quiet (char **argv)
{
    gint status = 0;
    GError *err = NULL;
    gboolean ok = g_spawn_sync (NULL, argv, NULL,
                                G_SPAWN_SEARCH_PATH |
                                G_SPAWN_STDOUT_TO_DEV_NULL |
                                G_SPAWN_STDERR_TO_DEV_NULL,
                                NULL, NULL, NULL, NULL, &status, &err);
    if (err) g_error_free (err);
    if (!ok) return FALSE;
#if GLIB_CHECK_VERSION(2, 70, 0)
    return g_spawn_check_wait_status (status, NULL);
#else
    return g_spawn_check_exit_status (status, NULL);
#endif
}

static gboolean
apply_shortcut (const char *old_accel, const char *new_accel)
{
    gboolean ok = TRUE;

    if (old_accel && *old_accel) {
        char *prop = g_strconcat ("/commands/custom/", old_accel, NULL);
        char *argv[] = { "xfconf-query", "-c", KB_CHANNEL, "-p", prop, "-r", NULL };
        run_quiet (argv);                      /* ignora se não existia */
        g_free (prop);
    }

    if (new_accel && *new_accel) {
        char *ov[] = { "xfconf-query", "-c", KB_CHANNEL,
                       "-p", "/commands/custom/override",
                       "-n", "-t", "bool", "-s", "true", NULL };
        run_quiet (ov);

        char *prop = g_strconcat ("/commands/custom/", new_accel, NULL);
        char *argv[] = { "xfconf-query", "-c", KB_CHANNEL, "-p", prop,
                         "-n", "-t", "string", "-s", MENU_CMD, NULL };
        ok = run_quiet (argv);
        g_free (prop);
    }
    return ok;
}

/* ------------------------------------------------------------------ */
/* Captura de atalho                                                   */
/* ------------------------------------------------------------------ */

typedef struct {
    GtkWidget *dialog;
    GtkWidget *hint;
    char      *accel;        /* resultado */
    gboolean   cleared;
    gboolean   super_pending;
} Capture;

static gboolean
is_super (guint k)
{
    return k == GDK_KEY_Super_L || k == GDK_KEY_Super_R;
}

static gboolean
cap_key_press (GtkWidget *w, GdkEventKey *e, Capture *cap)
{
    (void) w;
    GdkModifierType mods = e->state & gtk_accelerator_get_default_mod_mask ();

    if (e->keyval == GDK_KEY_Escape && !mods) {
        gtk_dialog_response (GTK_DIALOG (cap->dialog), GTK_RESPONSE_CANCEL);
        return TRUE;
    }
    if (e->keyval == GDK_KEY_BackSpace && !mods) {
        cap->cleared = TRUE;
        gtk_dialog_response (GTK_DIALOG (cap->dialog), GTK_RESPONSE_ACCEPT);
        return TRUE;
    }
    if (e->is_modifier) {
        /* Super sozinha: valida ao soltar, se nenhuma outra tecla entrar */
        cap->super_pending = is_super (e->keyval) && !mods;
        return TRUE;
    }
    cap->super_pending = FALSE;

    /* tecla "base" sem o efeito do Shift (ex.: Shift+1 -> 1) */
    guint keyval = 0;
    GdkModifierType consumed = 0;
    gdk_keymap_translate_keyboard_state (gdk_keymap_get_for_display (gdk_display_get_default ()),
                                         e->hardware_keycode, e->state, e->group,
                                         &keyval, NULL, NULL, &consumed);
    mods &= ~consumed;
    keyval = gdk_keyval_to_lower (keyval ? keyval : e->keyval);

    gboolean fkey = keyval >= GDK_KEY_F1 && keyval <= GDK_KEY_F12;
    if (!mods && !fkey) {
        gtk_label_set_text (GTK_LABEL (cap->hint),
                            "Inclua uma tecla modificadora (Ctrl, Alt, Super…).");
        return TRUE;
    }

    cap->accel = gtk_accelerator_name (keyval, mods);
    gtk_dialog_response (GTK_DIALOG (cap->dialog), GTK_RESPONSE_ACCEPT);
    return TRUE;
}

static gboolean
cap_key_release (GtkWidget *w, GdkEventKey *e, Capture *cap)
{
    (void) w;
    if (cap->super_pending && is_super (e->keyval)) {
        cap->accel = g_strdup (e->keyval == GDK_KEY_Super_L ? "Super_L" : "Super_R");
        gtk_dialog_response (GTK_DIALOG (cap->dialog), GTK_RESPONSE_ACCEPT);
        return TRUE;
    }
    return FALSE;
}

/* devolve TRUE se o usuário definiu/limpou; *out = nova combinação ou NULL */
static gboolean
capture_shortcut (GtkWindow *parent, char **out)
{
    Capture cap = { 0 };

    cap.dialog = gtk_dialog_new_with_buttons ("Definir atalho", parent,
                     GTK_DIALOG_MODAL, "_Cancelar", GTK_RESPONSE_CANCEL, NULL);
    gtk_window_set_default_size (GTK_WINDOW (cap.dialog), 380, 150);

    GtkWidget *box = gtk_dialog_get_content_area (GTK_DIALOG (cap.dialog));
    gtk_container_set_border_width (GTK_CONTAINER (box), 18);
    gtk_box_set_spacing (GTK_BOX (box), 10);

    GtkWidget *l1 = gtk_label_new ("Pressione a combinação de teclas desejada…");
    GtkWidget *l2 = gtk_label_new ("Esc cancela · Backspace remove o atalho");
    cap.hint = gtk_label_new ("");
    gtk_style_context_add_class (gtk_widget_get_style_context (l2), "dim-label");
    gtk_box_pack_start (GTK_BOX (box), l1, FALSE, FALSE, 0);
    gtk_box_pack_start (GTK_BOX (box), l2, FALSE, FALSE, 0);
    gtk_box_pack_start (GTK_BOX (box), cap.hint, FALSE, FALSE, 0);

    g_signal_connect (cap.dialog, "key-press-event", G_CALLBACK (cap_key_press), &cap);
    g_signal_connect (cap.dialog, "key-release-event", G_CALLBACK (cap_key_release), &cap);

    gtk_widget_show_all (cap.dialog);
    int r = gtk_dialog_run (GTK_DIALOG (cap.dialog));
    gtk_widget_destroy (cap.dialog);

    if (r != GTK_RESPONSE_ACCEPT) {
        g_free (cap.accel);
        return FALSE;
    }
    *out = cap.cleared ? NULL : cap.accel;
    return TRUE;
}

/* ------------------------------------------------------------------ */
/* Janela de propriedades                                              */
/* ------------------------------------------------------------------ */

typedef struct {
    MenuPlugin *mp;
    GtkWidget  *key_btn;
    GtkWidget  *status;
    GtkWidget  *spins[5];
    char       *current;     /* atalho atual (GTK accel string) ou NULL */
} Props;

static void
props_refresh (Props *p)
{
    if (p->current && *p->current) {
        guint k = 0; GdkModifierType m = 0;
        gtk_accelerator_parse (p->current, &k, &m);
        char *label;
        if (g_strcmp0 (p->current, "Super_L") == 0)      label = g_strdup ("Super (esquerda)");
        else if (g_strcmp0 (p->current, "Super_R") == 0) label = g_strdup ("Super (direita)");
        else label = k ? gtk_accelerator_get_label (k, m) : g_strdup (p->current);
        gtk_button_set_label (GTK_BUTTON (p->key_btn), label);
        g_free (label);
    } else {
        gtk_button_set_label (GTK_BUTTON (p->key_btn), "Nenhum — clique para definir");
    }
}

static void
props_set (Props *p, const char *accel)
{
    char *old = g_strdup (p->current);
    gboolean ok = apply_shortcut (old, accel);

    if (ok) {
        g_free (p->current);
        p->current = (accel && *accel) ? g_strdup (accel) : NULL;
        cfg_save_shortcut (p->current);
        gtk_label_set_text (GTK_LABEL (p->status),
                            p->current ? "Atalho aplicado." : "Atalho removido.");
    } else {
        /* não conseguiu gravar: restaura o anterior */
        apply_shortcut (accel, old);
        gtk_label_set_text (GTK_LABEL (p->status),
            "Não foi possível gravar o atalho (xfconf-query disponível?).");
    }
    props_refresh (p);
    g_free (old);
}

static void
on_key_btn_clicked (GtkButton *b, Props *p)
{
    (void) b;
    char *accel = NULL;
    GtkWindow *parent = GTK_WINDOW (gtk_widget_get_toplevel (p->key_btn));

    if (capture_shortcut (parent, &accel))
        props_set (p, accel);
    g_free (accel);
}

static void
on_clear_clicked (GtkButton *b, Props *p)
{
    (void) b;
    props_set (p, NULL);
}

static void
on_default_clicked (GtkButton *b, Props *p)
{
    (void) b;
    props_set (p, DEFAULT_SHORTCUT);
}

static void
on_spin_changed (GtkSpinButton *sp, MenuPlugin *mp)
{
    const char *key = g_object_get_data (G_OBJECT (sp), "key");
    cfg_set_int (key, gtk_spin_button_get_value_as_int (sp));
    schedule_reload (mp);
}

static void
on_hover_toggled (GtkToggleButton *t, MenuPlugin *mp)
{
    cfg_set_bool ("hover_category", gtk_toggle_button_get_active (t));
    schedule_reload (mp);
}

static void
on_reset_clicked (GtkButton *b, Props *p)
{
    (void) b;
    for (int i = 0; i < N_OPTS; i++)
        gtk_spin_button_set_value (GTK_SPIN_BUTTON (p->spins[i]), OPTS[i].def);
}

static void
props_free (Props *p)
{
    g_free (p->current);
    g_free (p);
}

static void
on_props_response (GtkDialog *d, gint resp, MenuPlugin *mp)
{
    (void) resp;
    gtk_widget_destroy (GTK_WIDGET (d));
    mp->dialog = NULL;
    xfce_panel_plugin_unblock_menu (mp->plugin);
}

static void
on_configure (XfcePanelPlugin *plugin, MenuPlugin *mp)
{
    (void) plugin;
    if (mp->dialog) {
        gtk_window_present (GTK_WINDOW (mp->dialog));
        return;
    }
    xfce_panel_plugin_block_menu (mp->plugin);

    GtkWidget *d = gtk_dialog_new_with_buttons ("Menu Moderno — Propriedades", NULL,
                       0, "_Fechar", GTK_RESPONSE_CLOSE, NULL);
    mp->dialog = d;
    gtk_window_set_icon_name (GTK_WINDOW (d), MENU_ICON);
    gtk_window_set_position (GTK_WINDOW (d), GTK_WIN_POS_CENTER);
    gtk_window_set_default_size (GTK_WINDOW (d), 520, -1);

    GtkWidget *box = gtk_dialog_get_content_area (GTK_DIALOG (d));
    gtk_container_set_border_width (GTK_CONTAINER (box), 18);
    gtk_box_set_spacing (GTK_BOX (box), 12);

    /* cabeçalho: nome + versão */
    GtkWidget *hb = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 12);
    GtkWidget *ic = gtk_image_new_from_icon_name (MENU_ICON, GTK_ICON_SIZE_DIALOG);
    GtkWidget *vb = gtk_box_new (GTK_ORIENTATION_VERTICAL, 2);
    GtkWidget *name = gtk_label_new (NULL);
    gtk_label_set_markup (GTK_LABEL (name), "<span size='x-large' weight='bold'>Menu Moderno</span>");
    char *vtxt = g_strdup_printf ("Versão %s", MENU_VERSION);
    GtkWidget *ver = gtk_label_new (vtxt);
    g_free (vtxt);
    gtk_widget_set_halign (name, GTK_ALIGN_START);
    gtk_widget_set_halign (ver, GTK_ALIGN_START);
    gtk_style_context_add_class (gtk_widget_get_style_context (ver), "dim-label");
    gtk_box_pack_start (GTK_BOX (vb), name, FALSE, FALSE, 0);
    gtk_box_pack_start (GTK_BOX (vb), ver, FALSE, FALSE, 0);
    gtk_box_pack_start (GTK_BOX (hb), ic, FALSE, FALSE, 0);
    gtk_box_pack_start (GTK_BOX (hb), vb, TRUE, TRUE, 0);
    gtk_box_pack_start (GTK_BOX (box), hb, FALSE, FALSE, 0);

    gtk_box_pack_start (GTK_BOX (box), gtk_separator_new (GTK_ORIENTATION_HORIZONTAL),
                        FALSE, FALSE, 0);

    /* atalho */
    Props *p = g_new0 (Props, 1);
    p->mp = mp;
    p->current = cfg_load_shortcut ();
    g_object_set_data_full (G_OBJECT (d), "props", p, (GDestroyNotify) props_free);

    GtkWidget *row = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 8);
    GtkWidget *lbl = gtk_label_new ("Atalho de teclado:");
    p->key_btn = gtk_button_new ();
    GtkWidget *clr = gtk_button_new_from_icon_name ("edit-clear-symbolic", GTK_ICON_SIZE_BUTTON);
    gtk_widget_set_tooltip_text (clr, "Remover atalho");
    gtk_box_pack_start (GTK_BOX (row), lbl, FALSE, FALSE, 0);
    gtk_box_pack_start (GTK_BOX (row), p->key_btn, TRUE, TRUE, 0);
    GtkWidget *def = gtk_button_new_from_icon_name ("document-revert-symbolic", GTK_ICON_SIZE_BUTTON);
    gtk_widget_set_tooltip_text (def, "Restaurar padrão (Super)");
    gtk_box_pack_start (GTK_BOX (row), clr, FALSE, FALSE, 0);
    gtk_box_pack_start (GTK_BOX (row), def, FALSE, FALSE, 0);
    g_signal_connect (def, "clicked", G_CALLBACK (on_default_clicked), p);
    gtk_box_pack_start (GTK_BOX (box), row, FALSE, FALSE, 0);

    p->status = gtk_label_new ("");
    gtk_widget_set_halign (p->status, GTK_ALIGN_START);
    gtk_box_pack_start (GTK_BOX (box), p->status, FALSE, FALSE, 0);

    GtkWidget *info = gtk_label_new (
        "O menu abre no mesmo canto da tela em que este applet está, "
        "inclusive quando acionado pelo atalho.");
    gtk_label_set_line_wrap (GTK_LABEL (info), TRUE);
    gtk_label_set_xalign (GTK_LABEL (info), 0);
    gtk_style_context_add_class (gtk_widget_get_style_context (info), "dim-label");
    gtk_box_pack_start (GTK_BOX (box), info, FALSE, FALSE, 0);

    /* comportamento */
    GtkWidget *hover = gtk_check_button_new_with_label ("Trocar de categoria ao passar o mouse");
    gtk_toggle_button_set_active (GTK_TOGGLE_BUTTON (hover), cfg_get_bool ("hover_category", FALSE));
    g_signal_connect (hover, "toggled", G_CALLBACK (on_hover_toggled), mp);
    gtk_box_pack_start (GTK_BOX (box), hover, FALSE, FALSE, 0);

    /* aparência */
    gtk_box_pack_start (GTK_BOX (box), gtk_separator_new (GTK_ORIENTATION_HORIZONTAL),
                        FALSE, FALSE, 4);
    GtkWidget *ah = gtk_label_new (NULL);
    gtk_label_set_markup (GTK_LABEL (ah), "<b>Tamanhos</b>");
    gtk_widget_set_halign (ah, GTK_ALIGN_START);
    gtk_box_pack_start (GTK_BOX (box), ah, FALSE, FALSE, 0);

    GtkWidget *grid = gtk_grid_new ();
    gtk_grid_set_row_spacing (GTK_GRID (grid), 8);
    gtk_grid_set_column_spacing (GTK_GRID (grid), 12);
    for (int i = 0; i < N_OPTS; i++) {
        GtkWidget *l = gtk_label_new (OPTS[i].label);
        gtk_widget_set_halign (l, GTK_ALIGN_START);
        gtk_widget_set_hexpand (l, TRUE);

        GtkWidget *sp = gtk_spin_button_new_with_range (OPTS[i].lo, OPTS[i].hi, OPTS[i].step);
        gtk_spin_button_set_value (GTK_SPIN_BUTTON (sp), cfg_get_int (OPTS[i].key, OPTS[i].def));
        g_object_set_data (G_OBJECT (sp), "key", (gpointer) OPTS[i].key);
        g_signal_connect (sp, "value-changed", G_CALLBACK (on_spin_changed), mp);
        p->spins[i] = sp;

        gtk_grid_attach (GTK_GRID (grid), l,  0, i, 1, 1);
        gtk_grid_attach (GTK_GRID (grid), sp, 1, i, 1, 1);
    }
    gtk_box_pack_start (GTK_BOX (box), grid, FALSE, FALSE, 0);

    GtkWidget *rst = gtk_button_new_with_label ("Restaurar tamanhos padrão");
    gtk_widget_set_halign (rst, GTK_ALIGN_START);
    g_signal_connect (rst, "clicked", G_CALLBACK (on_reset_clicked), p);
    gtk_box_pack_start (GTK_BOX (box), rst, FALSE, FALSE, 0);

    GtkWidget *note = gtk_label_new ("As alterações são aplicadas na próxima vez que o menu abrir.");
    gtk_widget_set_halign (note, GTK_ALIGN_START);
    gtk_style_context_add_class (gtk_widget_get_style_context (note), "dim-label");
    gtk_box_pack_start (GTK_BOX (box), note, FALSE, FALSE, 0);

    g_signal_connect (p->key_btn, "clicked", G_CALLBACK (on_key_btn_clicked), p);
    g_signal_connect (clr, "clicked", G_CALLBACK (on_clear_clicked), p);
    g_signal_connect (d, "response", G_CALLBACK (on_props_response), mp);

    props_refresh (p);
    gtk_widget_show_all (d);
}

/* ------------------------------------------------------------------ */
/* Plugin                                                              */
/* ------------------------------------------------------------------ */

static gboolean
on_size_changed (XfcePanelPlugin *plugin, gint size, MenuPlugin *mp)
{
    gint row = size / xfce_panel_plugin_get_nrows (plugin);
    gint icon = row - 8;
    if (icon < 16) icon = 16;

    gtk_image_set_pixel_size (GTK_IMAGE (mp->image), icon);
    gtk_widget_set_size_request (GTK_WIDGET (plugin), row, row);
    return TRUE;
}

static void
on_free_data (XfcePanelPlugin *plugin, MenuPlugin *mp)
{
    (void) plugin;
    if (mp->push_src) g_source_remove (mp->push_src);
    if (mp->reload_src) g_source_remove (mp->reload_src);
    if (mp->dialog) gtk_widget_destroy (mp->dialog);
    g_free (mp);
}

/* primeira vez: define o atalho padrão (Super) */
static gboolean
apply_default_shortcut_idle (gpointer data)
{
    (void) data;
    if (!cfg_shortcut_configured ()) {
        if (apply_shortcut (NULL, DEFAULT_SHORTCUT))
            cfg_save_shortcut (DEFAULT_SHORTCUT);
    }
    return G_SOURCE_REMOVE;
}

static void
menu_plugin_construct (XfcePanelPlugin *plugin)
{
    MenuPlugin *mp = g_new0 (MenuPlugin, 1);
    mp->plugin = plugin;

    xfce_panel_plugin_set_small (plugin, TRUE);

    mp->button = xfce_panel_create_button ();
    gtk_button_set_relief (GTK_BUTTON (mp->button), GTK_RELIEF_NONE);
    gtk_widget_set_tooltip_text (mp->button, "Menu de aplicativos");

    mp->image = gtk_image_new_from_icon_name (MENU_ICON, GTK_ICON_SIZE_BUTTON);
    gtk_container_add (GTK_CONTAINER (mp->button), mp->image);
    gtk_container_add (GTK_CONTAINER (plugin), mp->button);

    xfce_panel_plugin_add_action_widget (plugin, mp->button);
    xfce_panel_plugin_menu_show_configure (plugin);

    g_signal_connect (mp->button, "clicked", G_CALLBACK (on_button_clicked), mp);
    g_signal_connect (mp->button, "size-allocate", G_CALLBACK (on_button_allocate), mp);
    g_signal_connect (plugin, "size-changed", G_CALLBACK (on_size_changed), mp);
    g_signal_connect (plugin, "screen-position-changed", G_CALLBACK (on_position_changed), mp);
    g_signal_connect (plugin, "configure-plugin", G_CALLBACK (on_configure), mp);
    g_signal_connect (plugin, "free-data", G_CALLBACK (on_free_data), mp);

    gtk_widget_show_all (GTK_WIDGET (plugin));

    /* pré-carrega o menu escondido e informa onde o applet está */
    spawn (MENU_CMD " --daemon");
    schedule_push (mp, 1500);
    g_idle_add (apply_default_shortcut_idle, NULL);
}

XFCE_PANEL_PLUGIN_REGISTER (menu_plugin_construct)
