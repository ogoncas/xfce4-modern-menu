/*
 * Plugin (applet) do painel do XFCE para o xfce4-modern-menu.
 * Mostra um botão no painel; ao clicar, abre/fecha o menu.
 * O menu em si roda no processo residente "xfce4-modern-menu".
 */

#include <gtk/gtk.h>
#include <libxfce4panel/libxfce4panel.h>

#define MENU_CMD   "xfce4-modern-menu"
#define MENU_ICON  "start-here"

typedef struct {
    GtkWidget *button;
    GtkWidget *image;
} MenuPlugin;

static void
spawn (const char *cmd)
{
    GError *err = NULL;
    if (!g_spawn_command_line_async (cmd, &err)) {
        g_warning ("modern-menu: falha ao executar '%s': %s", cmd, err->message);
        g_error_free (err);
    }
}

static void
on_button_clicked (GtkButton *b, gpointer data)
{
    (void) b; (void) data;
    spawn (MENU_CMD);            /* alterna abrir/fechar (cliente leve) */
}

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
    g_free (mp);
}

static void
menu_plugin_construct (XfcePanelPlugin *plugin)
{
    MenuPlugin *mp = g_new0 (MenuPlugin, 1);

    xfce_panel_plugin_set_small (plugin, TRUE);

    mp->button = xfce_panel_create_button ();
    gtk_button_set_relief (GTK_BUTTON (mp->button), GTK_RELIEF_NONE);
    gtk_widget_set_tooltip_text (mp->button, "Menu de aplicativos");

    mp->image = gtk_image_new_from_icon_name (MENU_ICON, GTK_ICON_SIZE_BUTTON);
    gtk_container_add (GTK_CONTAINER (mp->button), mp->image);
    gtk_container_add (GTK_CONTAINER (plugin), mp->button);

    xfce_panel_plugin_add_action_widget (plugin, mp->button);

    g_signal_connect (mp->button, "clicked", G_CALLBACK (on_button_clicked), NULL);
    g_signal_connect (plugin, "size-changed", G_CALLBACK (on_size_changed), mp);
    g_signal_connect (plugin, "free-data", G_CALLBACK (on_free_data), mp);

    gtk_widget_show_all (GTK_WIDGET (plugin));

    /* pré-carrega o menu escondido: o primeiro clique já é instantâneo */
    spawn (MENU_CMD " --daemon");
}

XFCE_PANEL_PLUGIN_REGISTER (menu_plugin_construct)
