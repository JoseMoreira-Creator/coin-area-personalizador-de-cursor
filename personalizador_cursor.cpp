#include <gtk/gtk.h>
#include <X11/Xcursor/Xcursor.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace fs = std::filesystem;

struct Theme {
    std::string id;
    std::string name;
    std::vector<int> sizes;
    std::string path;
    size_t cursor_count = 0;
};

struct PreviewAnimation {
    GtkWidget* image = nullptr;
    XcursorImages* frames = nullptr;
    int frame = 0;
    gint64 next_frame_us = 0;
};

struct AppState {
    std::string home;
    std::string theme;
    std::string aplicador;

    std::vector<Theme> themes;
    std::vector<PreviewAnimation> preview_animations;
    guint preview_timer_id = 0;

    GtkWidget* combo;
    GtkWidget* scale;
    GtkWidget* value_label;
    GtkWidget* sizes_label;
    GtkWidget* status;
    GtkWidget* apply_button;
    GtkWidget* preview_grid;
    GtkWidget* info_label;
    GtkWidget* animation_scale;
    GtkWidget* animation_value_label;
};

static std::string trim(std::string s) {
    auto a = s.find_first_not_of(" \t\r\n");
    if (a == std::string::npos) return "";

    auto b = s.find_last_not_of(" \t\r\n");
    return s.substr(a, b - a + 1);
}

static std::string read_value(
    const std::string& file,
    const std::string& key) {

    std::ifstream in(file);
    std::string line;

    while (std::getline(in, line)) {
        auto pos = line.find('=');
        if (pos == std::string::npos) continue;

        if (trim(line.substr(0, pos)) == key) {
            std::string value = trim(line.substr(pos + 1));

            if (value.size() >= 2 &&
                ((value.front() == '"' && value.back() == '"') ||
                 (value.front() == '\'' && value.back() == '\''))) {
                value = value.substr(1, value.size() - 2);
            }

            return value;
        }
    }

    return "";
}

static std::string current_theme(const std::string& home) {
    std::string theme = read_value(
        home + "/.icons/default/index.theme", "Inherits");

    if (theme.empty()) {
        theme = read_value(
            home + "/.local/share/icons/default/index.theme",
            "Inherits");
    }

    if (theme.empty()) {
        theme = read_value(
            home + "/.config/gtk-3.0/settings.ini",
            "gtk-cursor-theme-name");
    }

    if (theme.empty()) theme = "DMZ-Black";

    return theme;
}

static int current_size(const std::string& home) {
    std::string value = read_value(
        home + "/.config/gtk-3.0/settings.ini",
        "gtk-cursor-theme-size");

    if (value.empty()) {
        value = read_value(
            home + "/.gtkrc-2.0",
            "gtk-cursor-theme-size");
    }

    try {
        if (!value.empty())
            return std::clamp(std::stoi(value), 16, 64);
    } catch (...) {}

    return 24;
}

// Le um inteiro de 32 bits no formato little-endian do Xcursor.
static bool read_u32(std::ifstream& in, uint32_t& value) {
    unsigned char b[4];

    if (!in.read(reinterpret_cast<char*>(b), 4))
        return false;

    value =
        static_cast<uint32_t>(b[0]) |
        (static_cast<uint32_t>(b[1]) << 8) |
        (static_cast<uint32_t>(b[2]) << 16) |
        (static_cast<uint32_t>(b[3]) << 24);

    return true;
}

// Obtém os tamanhos nominais das imagens dentro de um arquivo Xcursor.
static void read_cursor_file(
    const fs::path& file,
    std::set<int>& sizes) {

    std::ifstream in(file, std::ios::binary);
    if (!in) return;

    uint32_t magic, header, version, count;

    if (!read_u32(in, magic) ||
        !read_u32(in, header) ||
        !read_u32(in, version) ||
        !read_u32(in, count)) {
        return;
    }

    if (magic != 0x72756358 || header < 16 || count > 4096)
        return;

    constexpr uint32_t IMAGE_TYPE = 0xfffd0002;

    in.seekg(static_cast<std::streamoff>(header), std::ios::beg);

    for (uint32_t i = 0; i < count; ++i) {
        uint32_t type, subtype, position;

        if (!read_u32(in, type) ||
            !read_u32(in, subtype) ||
            !read_u32(in, position)) {
            break;
        }

        (void)subtype;

        if (type != IMAGE_TYPE)
            continue;

        std::streampos resume = in.tellg();

        in.seekg(static_cast<std::streamoff>(position), std::ios::beg);

        uint32_t chunk_header, chunk_type;
        uint32_t chunk_subtype, chunk_version;
        uint32_t width, height;

        bool valid =
            read_u32(in, chunk_header) &&
            read_u32(in, chunk_type) &&
            read_u32(in, chunk_subtype) &&
            read_u32(in, chunk_version) &&
            read_u32(in, width) &&
            read_u32(in, height);

        if (valid &&
            chunk_header >= 36 &&
            chunk_type == IMAGE_TYPE &&
            width > 0 && width <= 512 &&
            height > 0 && height <= 512) {

            // Registra a dimensão real da imagem, não o tamanho nominal.
            sizes.insert(static_cast<int>(std::max(width, height)));
        }

        in.clear();
        in.seekg(resume);
    }
}

static std::string theme_name(const fs::path& dir) {
    std::string name = read_value(
        (dir / "index.theme").string(), "Name");

    return name.empty() ? dir.filename().string() : name;
}

static std::vector<int> scan_sizes(const fs::path& cursor_dir) {
    std::set<int> sizes;

    // Primeiro tenta identificar os tamanhos da seta principal.
    const std::vector<std::string> primary = {
        "left_ptr",
        "default",
        "arrow",
        "top_left_arrow"
    };

    for (const auto& name : primary) {
        read_cursor_file(cursor_dir / name, sizes);
        if (!sizes.empty()) break;
    }

    // Caso não encontre a seta, consulta os demais cursores.
    if (sizes.empty()) {
        std::error_code ec;

        for (fs::directory_iterator it(cursor_dir, ec), end;
             !ec && it != end; it.increment(ec)) {

            std::error_code file_ec;

            if (it->is_regular_file(file_ec))
                read_cursor_file(it->path(), sizes);
        }
    }

    return {sizes.begin(), sizes.end()};
}

static void discover_themes(AppState& app) {
    app.themes.clear();

    const std::vector<fs::path> bases = {
        app.home + "/.icons",
        app.home + "/.local/share/icons",
        "/usr/share/icons"
    };

    // O primeiro diretório encontrado tem prioridade.
    std::map<std::string, Theme> found;

    for (const auto& base : bases) {
        std::error_code ec;

        if (!fs::is_directory(base, ec)) continue;

        for (fs::directory_iterator it(base, ec), end;
             !ec && it != end; it.increment(ec)) {

            std::error_code dir_ec;

            if (!it->is_directory(dir_ec)) continue;

            fs::path cursor_dir = it->path() / "cursors";

            if (!fs::is_directory(cursor_dir, dir_ec))
                continue;

            std::string id = it->path().filename().string();

            if (found.count(id)) continue;

            Theme theme;
            theme.id = id;
            theme.name = theme_name(it->path());
            theme.sizes = scan_sizes(cursor_dir);
            theme.path = it->path().string();

            std::error_code count_ec;
            for (fs::directory_iterator ci(cursor_dir, count_ec), ce;
                 !count_ec && ci != ce; ci.increment(count_ec)) {
                std::error_code file_ec;
                if (ci->is_regular_file(file_ec))
                    ++theme.cursor_count;
            }

            found.emplace(id, std::move(theme));
        }
    }

    for (auto& item : found)
        app.themes.push_back(std::move(item.second));

    // Mantém disponível o tema atual, mesmo se não for localizado.
    bool current_found = false;

    for (const auto& theme : app.themes) {
        if (theme.id == app.theme) {
            current_found = true;
            break;
        }
    }

    if (!current_found) {
        Theme theme;
        theme.id = app.theme;
        theme.name = app.theme;
        app.themes.push_back(std::move(theme));
    }
}

static const Theme* selected_theme(AppState* app) {
    for (const auto& theme : app->themes) {
        if (theme.id == app->theme)
            return &theme;
    }

    return nullptr;
}

static int nearest_size(int requested, const std::vector<int>& sizes) {
    if (sizes.empty()) return requested;

    return *std::min_element(
        sizes.begin(), sizes.end(),
        [requested](int a, int b) {
            return std::abs(a - requested) <
                   std::abs(b - requested);
        });
}

static void update_size_info(AppState* app) {
    const Theme* theme = selected_theme(app);

    gtk_scale_clear_marks(GTK_SCALE(app->scale));

    if (!theme || theme->sizes.empty()) {
        gtk_label_set_text(
            GTK_LABEL(app->sizes_label),
            "Não foi possível identificar as dimensões das imagens da seta. "
            "O controle continua livre entre 16 e 64.");
        return;
    }

    std::string text =
        "Dimensões reais encontradas nas imagens da seta: ";

    for (size_t i = 0; i < theme->sizes.size(); ++i) {
        if (i) text += ", ";

        text += std::to_string(theme->sizes[i]);
        text += " px";

        // As marcas são apenas referências visuais.
        // Elas não limitam o controle deslizante.
        if (theme->sizes[i] >= 16 && theme->sizes[i] <= 64) {
            gtk_scale_add_mark(
                GTK_SCALE(app->scale),
                theme->sizes[i],
                GTK_POS_BOTTOM,
                nullptr);
        }
    }

    gtk_label_set_text(
        GTK_LABEL(app->sizes_label), text.c_str());
}

static void update_theme_details(AppState* app) {
    const Theme* theme = selected_theme(app);
    if (!theme) return;

    std::string text =
        "Tema: " + theme->name + "\n" +
        "Identificador: " + theme->id + "\n" +
        "Origem: " +
        (theme->path.empty() ? "Não localizada" : theme->path) + "\n" +
        "Arquivos de cursor: " +
        std::to_string(theme->cursor_count) + "\n" +
        "Dimensões detectadas: ";

    if (theme->sizes.empty()) {
        text += "não identificadas";
    } else {
        for (size_t i = 0; i < theme->sizes.size(); ++i) {
            if (i) text += ", ";
            text += std::to_string(theme->sizes[i]) + " px";
        }
    }

    gtk_label_set_text(GTK_LABEL(app->info_label), text.c_str());
}


static GdkPixbuf* cursor_to_pixbuf(XcursorImage* cursor) {
    if (!cursor) return nullptr;

    GdkPixbuf* pixbuf = gdk_pixbuf_new(
        GDK_COLORSPACE_RGB, TRUE, 8,
        static_cast<int>(cursor->width),
        static_cast<int>(cursor->height));

    if (!pixbuf) return nullptr;

    guchar* pixels = gdk_pixbuf_get_pixels(pixbuf);
    const int stride = gdk_pixbuf_get_rowstride(pixbuf);
    const int channels = gdk_pixbuf_get_n_channels(pixbuf);

    for (unsigned int y = 0; y < cursor->height; ++y) {
        for (unsigned int x = 0; x < cursor->width; ++x) {
            const uint32_t pixel =
                cursor->pixels[y * cursor->width + x];

            guchar* out = pixels + y * stride + x * channels;
            out[0] = static_cast<guchar>((pixel >> 16) & 0xff);
            out[1] = static_cast<guchar>((pixel >> 8) & 0xff);
            out[2] = static_cast<guchar>(pixel & 0xff);
            out[3] = static_cast<guchar>((pixel >> 24) & 0xff);
        }
    }

    return pixbuf;
}


static std::string animation_safe_key(std::string value);

static gint64 preview_frame_delay_us(
    AppState* app, XcursorImage* frame) {

    int speed = 100;

    if (app->animation_scale) {
        speed = static_cast<int>(std::lround(
            gtk_range_get_value(
                GTK_RANGE(app->animation_scale))));
    }

    speed = std::max(1, std::min(200, speed));

    unsigned int original_delay =
        frame && frame->delay ? frame->delay : 100;

    double adjusted =
        static_cast<double>(original_delay) * 100.0 / speed;

    adjusted = std::max(1.0, std::min(60000.0, adjusted));

    return static_cast<gint64>(
        std::llround(adjusted)) * 1000;
}

static void stop_preview_animations(AppState* app) {
    if (app->preview_timer_id) {
        g_source_remove(app->preview_timer_id);
        app->preview_timer_id = 0;
    }

    for (auto& animation : app->preview_animations) {
        if (animation.frames) {
            XcursorImagesDestroy(animation.frames);
            animation.frames = nullptr;
        }
    }

    app->preview_animations.clear();
}

static void preview_animation_reschedule(AppState* app) {
    const gint64 now = g_get_monotonic_time();

    for (auto& animation : app->preview_animations) {
        if (!animation.frames ||
            animation.frames->nimage <= 1)
            continue;

        if (animation.frame < 0 ||
            animation.frame >= animation.frames->nimage)
            animation.frame = 0;

        animation.next_frame_us =
            now + preview_frame_delay_us(
                app, animation.frames->images[animation.frame]);
    }
}

static gboolean preview_animation_tick(gpointer data) {
    auto* app = static_cast<AppState*>(data);

    if (app->preview_animations.empty()) {
        app->preview_timer_id = 0;
        return G_SOURCE_REMOVE;
    }

    const gint64 now = g_get_monotonic_time();

    for (auto& animation : app->preview_animations) {
        if (!animation.frames ||
            !animation.image ||
            animation.frames->nimage <= 1)
            continue;

        if (now < animation.next_frame_us)
            continue;

        animation.frame =
            (animation.frame + 1) % animation.frames->nimage;

        XcursorImage* frame =
            animation.frames->images[animation.frame];

        GdkPixbuf* pixbuf = cursor_to_pixbuf(frame);

        if (pixbuf) {
            gtk_image_set_from_pixbuf(
                GTK_IMAGE(animation.image), pixbuf);
            g_object_unref(pixbuf);
        }

        animation.next_frame_us =
            now + preview_frame_delay_us(app, frame);
    }

    return G_SOURCE_CONTINUE;
}

static void update_preview(AppState* app) {
    const int size = static_cast<int>(
        std::lround(gtk_range_get_value(
            GTK_RANGE(app->scale))));

    // Encerra os temporizadores e libera os quadros anteriores.
    stop_preview_animations(app);

    // Limpa os cartões da galeria anterior.
    GList* children = gtk_container_get_children(
        GTK_CONTAINER(app->preview_grid));

    for (GList* item = children; item; item = item->next)
        gtk_widget_destroy(GTK_WIDGET(item->data));

    g_list_free(children);

    const Theme* selected = nullptr;

    for (const auto& theme : app->themes) {
        if (theme.id == app->theme) {
            selected = &theme;
            break;
        }
    }

    if (!selected) {
        GtkWidget* label = gtk_label_new(
            "Selecione um tema para visualizar os cursores.");
        gtk_flow_box_insert(
            GTK_FLOW_BOX(app->preview_grid), label, -1);
        gtk_widget_show_all(app->preview_grid);
        return;
    }

    struct CursorCategory {
        const char* label;
        std::vector<std::string> names;
    };

    const std::vector<CursorCategory> categories = {
        {"Seta padrão", {"left_ptr", "default", "arrow", "top_left_arrow"}},
        {"Mão / Link", {"pointer", "hand2", "pointing_hand"}},
        {"Pegar", {"grab", "openhand"}},
        {"Arrastando", {"grabbing", "closedhand"}},
        {"Texto", {"text", "xterm", "ibeam", "I-beam"}},
        {"Aguarde", {"wait", "watch", "left_ptr_watch"}},
        {"Carregando", {"progress"}},
        {"Precisão", {"crosshair"}},
        {"Mover", {"move", "fleur", "all-scroll"}},
        {"Não permitido", {"not-allowed", "forbidden", "crossed_circle"}},
        {"Redimensionar H", {"e-resize", "w-resize", "h_double_arrow", "col-resize", "split_h"}},
        {"Redimensionar V", {"n-resize", "s-resize", "v_double_arrow", "row-resize"}},
        {"Diagonal ↗", {"ne-resize", "sw-resize", "nesw-resize"}},
        {"Diagonal ↖", {"nw-resize", "se-resize", "nwse-resize"}},
        {"Ajuda", {"help", "question_arrow"}},
        {"Copiar", {"copy", "copying"}},
        {"Menu", {"context-menu"}},
        {"Célula", {"cell"}},
        {"Zoom", {"zoom-in", "zoom-out"}},
        {"Alternativo", {"alias"}}
    };

    const fs::path backup_dir =
        fs::path(app->home) /
        ".local/share/coinarea/cursor-animation-backups" /
        animation_safe_key(selected->id) / "cursors";

    int displayed = 0;

    for (const auto& category : categories) {
        XcursorImages* frames = nullptr;
        std::string loaded_name;

        for (const auto& name : category.names) {
            const fs::path theme_file =
                fs::path(selected->path) / "cursors" / name;

            const fs::path backup_file = backup_dir / name;

            std::error_code ec;
            fs::path file = theme_file;

            // Prioriza a cópia original para que a prévia não
            // aplique a velocidade duas vezes após uma alteração.
            if (fs::is_regular_file(backup_file, ec))
                file = backup_file;

            ec.clear();
            if (!fs::is_regular_file(file, ec))
                continue;

            frames = XcursorFilenameLoadImages(
                file.c_str(), size);

            if (frames && frames->nimage > 0) {
                loaded_name = name;
                break;
            }

            if (frames) {
                XcursorImagesDestroy(frames);
                frames = nullptr;
            }
        }

        if (!frames)
            continue;

        GdkPixbuf* pixbuf =
            cursor_to_pixbuf(frames->images[0]);

        if (!pixbuf) {
            XcursorImagesDestroy(frames);
            continue;
        }

        GtkWidget* tile = gtk_frame_new(nullptr);
        gtk_widget_set_size_request(tile, 108, 108);

        GtkWidget* tile_box =
            gtk_box_new(GTK_ORIENTATION_VERTICAL, 5);

        GtkWidget* image = gtk_image_new_from_pixbuf(pixbuf);
        g_object_unref(pixbuf);

        gtk_widget_set_size_request(image, 56, 48);
        gtk_widget_set_halign(image, GTK_ALIGN_CENTER);

        GtkWidget* label = gtk_label_new(category.label);
        gtk_label_set_line_wrap(GTK_LABEL(label), TRUE);
        gtk_label_set_justify(GTK_LABEL(label), GTK_JUSTIFY_CENTER);
        gtk_widget_set_halign(label, GTK_ALIGN_CENTER);

        std::string tooltip =
            loaded_name + (frames->nimage > 1
                ? " · Animado"
                : " · Estático");

        gtk_widget_set_tooltip_text(image, tooltip.c_str());

        gtk_box_pack_start(
            GTK_BOX(tile_box), image, TRUE, TRUE, 4);

        gtk_box_pack_start(
            GTK_BOX(tile_box), label, FALSE, FALSE, 2);

        gtk_container_add(GTK_CONTAINER(tile), tile_box);

        gtk_flow_box_insert(
            GTK_FLOW_BOX(app->preview_grid), tile, -1);

        if (frames->nimage > 1) {
            PreviewAnimation animation;
            animation.image = image;
            animation.frames = frames;
            animation.frame = 0;
            animation.next_frame_us =
                g_get_monotonic_time() +
                preview_frame_delay_us(app, frames->images[0]);

            app->preview_animations.push_back(animation);
        } else {
            XcursorImagesDestroy(frames);
        }

        ++displayed;
    }

    if (displayed == 0) {
        GtkWidget* label = gtk_label_new(
            "Nenhum cursor compatível foi encontrado neste tema.");
        gtk_flow_box_insert(
            GTK_FLOW_BOX(app->preview_grid), label, -1);
    }

    gtk_widget_show_all(app->preview_grid);

    // Um temporizador compartilhado para todos os cursores animados.
    if (!app->preview_animations.empty()) {
        app->preview_timer_id =
            g_timeout_add(10, preview_animation_tick, app);
    }
}


static void update_value(AppState* app) {
    int requested = static_cast<int>(
        std::lround(gtk_range_get_value(
            GTK_RANGE(app->scale))));

    std::string text = std::to_string(requested) + " px";

    gtk_label_set_text(
        GTK_LABEL(app->value_label), text.c_str());

    update_preview(app);
}

static void on_scale_changed(GtkRange*, gpointer data) {
    update_value(static_cast<AppState*>(data));
}

static void on_theme_changed(GtkComboBox* combo, gpointer data) {
    auto* app = static_cast<AppState*>(data);

    const gchar* id = gtk_combo_box_get_active_id(combo);
    if (!id) return;

    app->theme = id;

    update_size_info(app);
    update_theme_details(app);
    update_value(app);

    std::string text =
        "Tema selecionado: " + app->theme +
        ". Pressione Aplicar para confirmar.";

    gtk_label_set_text(
        GTK_LABEL(app->status), text.c_str());
}

static void apply_finished(
    GObject* source,
    GAsyncResult* result,
    gpointer data) {

    auto* app = static_cast<AppState*>(data);
    auto* process = G_SUBPROCESS(source);

    GError* error = nullptr;

    gboolean waited = g_subprocess_wait_finish(
        process, result, &error);

    if (waited && g_subprocess_get_successful(process)) {
        int size = static_cast<int>(
            std::lround(gtk_range_get_value(
                GTK_RANGE(app->scale))));

        std::string text =
            "Alterações aplicadas: " + app->theme +
            ", tamanho " + std::to_string(size) + ".";

        gtk_label_set_text(
            GTK_LABEL(app->status), text.c_str());
    } else {
        std::string text = "Erro ao aplicar as alterações.";

        if (error) {
            text += " ";
            text += error->message;
            g_error_free(error);
        }

        gtk_label_set_text(
            GTK_LABEL(app->status), text.c_str());
    }

    gtk_widget_set_sensitive(app->apply_button, TRUE);
    g_object_unref(process);
}

static void apply_changes(GtkButton*, gpointer data) {
    auto* app = static_cast<AppState*>(data);

    int size = static_cast<int>(
        std::lround(gtk_range_get_value(
            GTK_RANGE(app->scale))));

    std::string size_text = std::to_string(size);

    const gchar* arguments[] = {
        app->aplicador.c_str(),
        app->theme.c_str(),
        size_text.c_str(),
        nullptr
    };

    GError* error = nullptr;

    GSubprocess* process = g_subprocess_newv(
        arguments,
        static_cast<GSubprocessFlags>(
            G_SUBPROCESS_FLAGS_STDOUT_SILENCE |
            G_SUBPROCESS_FLAGS_STDERR_SILENCE),
        &error);

    if (!process) {
        std::string text = "Não foi possível iniciar o aplicador.";

        if (error) {
            text += " ";
            text += error->message;
            g_error_free(error);
        }

        gtk_label_set_text(
            GTK_LABEL(app->status), text.c_str());
        return;
    }

    gtk_widget_set_sensitive(app->apply_button, FALSE);

    gtk_label_set_text(
        GTK_LABEL(app->status), "Aplicando tema e tamanho...");

    g_subprocess_wait_async(
        process, nullptr, apply_finished, app);
}

static void refresh_themes(GtkButton*, gpointer data) {
    auto* app = static_cast<AppState*>(data);
    const std::string previous = app->theme;

    app->themes.clear();
    app->theme = current_theme(app->home);
    discover_themes(*app);

    bool previous_exists = false;
    for (const auto& theme : app->themes) {
        if (theme.id == previous) {
            previous_exists = true;
            break;
        }
    }

    if (previous_exists)
        app->theme = previous;

    gtk_combo_box_text_remove_all(
        GTK_COMBO_BOX_TEXT(app->combo));

    for (const auto& theme : app->themes) {
        std::string label =
            theme.name + " (" + theme.id + ")";

        gtk_combo_box_text_append(
            GTK_COMBO_BOX_TEXT(app->combo),
            theme.id.c_str(),
            label.c_str());
    }

    gtk_combo_box_set_active_id(
        GTK_COMBO_BOX(app->combo), app->theme.c_str());

    update_size_info(app);
    update_theme_details(app);
    update_preview(app);
    update_value(app);

    gtk_label_set_text(
        GTK_LABEL(app->status),
        "Lista de temas atualizada.");
}


static void show_import_message(
    GtkWindow* parent,
    GtkMessageType type,
    const std::string& message) {

    GtkWidget* dialog = gtk_message_dialog_new(
        parent,
        GTK_DIALOG_MODAL,
        type,
        GTK_BUTTONS_OK,
        "%s",
        message.c_str());

    gtk_dialog_run(GTK_DIALOG(dialog));
    gtk_widget_destroy(dialog);
}

static void import_theme(GtkButton*, gpointer data) {
    auto* app = static_cast<AppState*>(data);

    GtkWidget* chooser = gtk_file_chooser_dialog_new(
        "Importar novo tema de cursor",
        GTK_WINDOW(gtk_widget_get_toplevel(app->combo)),
        GTK_FILE_CHOOSER_ACTION_SELECT_FOLDER,
        "_Cancelar", GTK_RESPONSE_CANCEL,
        "_Importar", GTK_RESPONSE_ACCEPT,
        nullptr);

    gtk_file_chooser_set_select_multiple(
        GTK_FILE_CHOOSER(chooser), FALSE);

    const std::string desktop = app->home + "/Desktop";

    if (fs::is_directory(desktop)) {
        gtk_file_chooser_set_current_folder(
            GTK_FILE_CHOOSER(chooser), desktop.c_str());
    }

    const int response = gtk_dialog_run(GTK_DIALOG(chooser));

    if (response != GTK_RESPONSE_ACCEPT) {
        gtk_widget_destroy(chooser);
        return;
    }

    char* selected = gtk_file_chooser_get_filename(
        GTK_FILE_CHOOSER(chooser));

    gtk_widget_destroy(chooser);

    if (!selected) return;

    fs::path source(selected);
    g_free(selected);

    std::error_code ec;
    source = fs::canonical(source, ec);

    if (ec || !fs::is_directory(source)) {
        show_import_message(
            GTK_WINDOW(gtk_widget_get_toplevel(app->combo)),
            GTK_MESSAGE_ERROR,
            "Não foi possível acessar a pasta selecionada.");
        return;
    }

    const fs::path cursor_dir = source / "cursors";

    if (!fs::is_directory(cursor_dir)) {
        show_import_message(
            GTK_WINDOW(gtk_widget_get_toplevel(app->combo)),
            GTK_MESSAGE_ERROR,
            "Esta pasta não parece ser um tema de cursor.\n"
            "Não foi encontrada a pasta 'cursors'.");
        return;
    }

    size_t valid_files = 0;

    for (fs::directory_iterator it(cursor_dir, ec), end;
         !ec && it != end; it.increment(ec)) {

        std::error_code file_ec;

        if (it->is_regular_file(file_ec) &&
            !it->is_symlink(file_ec)) {
            ++valid_files;
        }
    }

    if (ec || valid_files == 0) {
        show_import_message(
            GTK_WINDOW(gtk_widget_get_toplevel(app->combo)),
            GTK_MESSAGE_ERROR,
            "A pasta 'cursors' não contém arquivos de cursor válidos.");
        return;
    }

    const fs::path icons_dir = fs::path(app->home) / ".icons";

    fs::create_directories(icons_dir, ec);

    if (ec) {
        show_import_message(
            GTK_WINDOW(gtk_widget_get_toplevel(app->combo)),
            GTK_MESSAGE_ERROR,
            "Não foi possível criar o diretório ~/.icons.");
        return;
    }

    const fs::path canonical_icons =
        fs::weakly_canonical(icons_dir, ec);

    if (ec) {
        show_import_message(
            GTK_WINDOW(gtk_widget_get_toplevel(app->combo)),
            GTK_MESSAGE_ERROR,
            "Não foi possível verificar o diretório de instalação.");
        return;
    }

    // Impede importar uma pasta de dentro do próprio ~/.icons.
    const fs::path relative =
        source.lexically_relative(canonical_icons);

    if (!relative.empty() &&
        *relative.begin() != "..") {
        show_import_message(
            GTK_WINDOW(gtk_widget_get_toplevel(app->combo)),
            GTK_MESSAGE_WARNING,
            "Selecione uma pasta externa a ~/.icons, "
            "como uma pasta na Área de Trabalho.");
        return;
    }

    std::string base_name = source.filename().string();

    if (base_name.empty() || base_name == "." || base_name == "..") {
        show_import_message(
            GTK_WINDOW(gtk_widget_get_toplevel(app->combo)),
            GTK_MESSAGE_ERROR,
            "Nome de tema inválido.");
        return;
    }

    // Evita sobrescrever temas já instalados.
    fs::path destination = icons_dir / base_name;
    int suffix = 2;

    while (fs::exists(destination)) {
        destination = icons_dir /
            (base_name + "-" + std::to_string(suffix++));
    }

    const fs::path staging = icons_dir /
        (".coinarea-import-" + base_name + "-" +
         std::to_string(g_get_real_time()));

    fs::create_directory(staging, ec);

    if (ec) {
        show_import_message(
            GTK_WINDOW(gtk_widget_get_toplevel(app->combo)),
            GTK_MESSAGE_ERROR,
            "Não foi possível preparar a instalação temporária.");
        return;
    }

    bool success = true;
    std::string error_message;

    // Copia somente diretórios e arquivos regulares.
    // Links simbólicos e arquivos especiais são ignorados.
    fs::recursive_directory_iterator it(
        source, fs::directory_options::skip_permission_denied, ec);
    fs::recursive_directory_iterator end;

    for (; !ec && it != end; it.increment(ec)) {
        const fs::path relative_path =
            it->path().lexically_relative(source);

        const fs::path target = staging / relative_path;

        std::error_code item_ec;

        if (it->is_symlink(item_ec)) {
            if (it->is_directory(item_ec))
                it.disable_recursion_pending();
            continue;
        }

        if (item_ec) {
            success = false;
            error_message = "Erro ao verificar um item da pasta.";
            break;
        }

        if (it->is_directory(item_ec)) {
            fs::create_directories(target, item_ec);
        } else if (it->is_regular_file(item_ec)) {
            fs::create_directories(target.parent_path(), item_ec);

            if (!item_ec) {
                fs::copy_file(
                    it->path(), target,
                    fs::copy_options::none, item_ec);
            }
        } else {
            continue;
        }

        if (item_ec) {
            success = false;
            error_message = "Erro ao copiar: " +
                relative_path.string();
            break;
        }
    }

    if (ec && success) {
        success = false;
        error_message = "Erro durante a leitura da pasta selecionada.";
    }

    if (success) {
        fs::rename(staging, destination, ec);

        if (ec) {
            success = false;
            error_message = "Não foi possível concluir a instalação.";
        }
    }

    if (!success) {
        std::error_code cleanup_ec;
        fs::remove_all(staging, cleanup_ec);

        show_import_message(
            GTK_WINDOW(gtk_widget_get_toplevel(app->combo)),
            GTK_MESSAGE_ERROR,
            "Importação não concluída.\n" + error_message);
        return;
    }

    // Seleciona o tema recém-importado e atualiza a interface.
    app->theme = destination.filename().string();

    refresh_themes(nullptr, app);

    gtk_label_set_text(
        GTK_LABEL(app->status),
        ("Tema importado com sucesso: " +
         destination.filename().string()).c_str());

    show_import_message(
        GTK_WINDOW(gtk_widget_get_toplevel(app->combo)),
        GTK_MESSAGE_INFO,
        "Tema instalado com sucesso!\n\n"
        "Local: " + destination.string() +
        "\nArquivos de cursor: " + std::to_string(valid_files));
}


static void import_archive(GtkButton*, gpointer data) {
    auto* app = static_cast<AppState*>(data);
    GtkWindow* parent = GTK_WINDOW(gtk_widget_get_toplevel(app->combo));

    GtkWidget* chooser = gtk_file_chooser_dialog_new(
        "Importar arquivo de tema ou cursor",
        parent,
        GTK_FILE_CHOOSER_ACTION_OPEN,
        "_Cancelar", GTK_RESPONSE_CANCEL,
        "_Importar", GTK_RESPONSE_ACCEPT,
        nullptr);

    GtkFileFilter* filter = gtk_file_filter_new();
    gtk_file_filter_set_name(filter,
        "Temas e cursores (*.tar.gz, *.tgz, *.tar, *.zip, *.gz)");
    gtk_file_filter_add_pattern(filter, "*.tar.gz");
    gtk_file_filter_add_pattern(filter, "*.tgz");
    gtk_file_filter_add_pattern(filter, "*.tar");
    gtk_file_filter_add_pattern(filter, "*.zip");
    gtk_file_filter_add_pattern(filter, "*.gz");
    gtk_file_chooser_add_filter(GTK_FILE_CHOOSER(chooser), filter);

    const std::string desktop = app->home + "/Desktop";
    if (fs::is_directory(desktop))
        gtk_file_chooser_set_current_folder(
            GTK_FILE_CHOOSER(chooser), desktop.c_str());

    if (gtk_dialog_run(GTK_DIALOG(chooser)) != GTK_RESPONSE_ACCEPT) {
        gtk_widget_destroy(chooser);
        return;
    }

    char* selected = gtk_file_chooser_get_filename(
        GTK_FILE_CHOOSER(chooser));
    gtk_widget_destroy(chooser);
    if (!selected) return;

    std::string archive(selected);
    g_free(selected);

    const std::string helper =
        app->home + "/Desktop/coinarea/coinarea personalizador de cursor/"
        "importar_tema_seguro.py";
    const std::string icons = app->home + "/.icons";

    gchar* argv[] = {
        const_cast<gchar*>("python3"),
        const_cast<gchar*>(helper.c_str()),
        const_cast<gchar*>(archive.c_str()),
        const_cast<gchar*>(icons.c_str()),
        nullptr
    };

    gchar* output = nullptr;
    gchar* errors = nullptr;
    gint status = 0;
    GError* error = nullptr;

    gboolean spawned = g_spawn_sync(
        nullptr, argv, nullptr, G_SPAWN_SEARCH_PATH,
        nullptr, nullptr, &output, &errors, &status, &error);

    bool success = spawned &&
        g_spawn_check_wait_status(status, nullptr);

    if (success && output && g_str_has_prefix(output, "OK\t")) {
        std::string result(output);
        std::string::size_type first = result.find('\t');
        std::string::size_type second = result.find('\t', first + 1);
        std::string theme_name = result.substr(first + 1, second - first - 1);
        std::string count = result.substr(second + 1);
        while (!count.empty() &&
               (count.back() == '\n' || count.back() == '\r'))
            count.pop_back();

        app->theme = theme_name;
        refresh_themes(nullptr, app);

        gtk_label_set_text(GTK_LABEL(app->status),
            ("Tema importado: " + theme_name).c_str());

        show_import_message(parent, GTK_MESSAGE_INFO,
            ("Tema instalado com sucesso!\n\nTema: " + theme_name +
             "\nArquivos de cursor: " + count).c_str());
    } else {
        std::string message = "Não foi possível importar o arquivo.";
        if (errors && *errors) message += "\n" + std::string(errors);
        else if (error) message += "\n" + std::string(error->message);
        show_import_message(parent, GTK_MESSAGE_ERROR, message);
    }

    g_free(output);
    g_free(errors);
    if (error) g_error_free(error);
}



static std::string animation_safe_key(std::string value) {
    for (char& c : value) {
        if (!((c >= 'a' && c <= 'z') ||
              (c >= 'A' && c <= 'Z') ||
              (c >= '0' && c <= '9') ||
              c == '-' || c == '_')) {
            c = '_';
        }
    }
    return value.empty() ? "tema" : value;
}

static fs::path animation_config_path(
    const std::string& home,
    const std::string& theme_id) {

    return fs::path(home) / ".config/coinarea/personalizador-cursor" /
        ("animacao-" + animation_safe_key(theme_id) + ".txt");
}

static int load_animation_speed(
    const std::string& home,
    const std::string& theme_id) {

    std::ifstream in(animation_config_path(home, theme_id));
    int speed = 100;
    if (in >> speed && speed >= 1 && speed <= 200)
        return speed;
    return 100;
}

static bool save_animation_speed(
    const std::string& home,
    const std::string& theme_id,
    int speed) {

    fs::path file = animation_config_path(home, theme_id);
    std::error_code ec;
    fs::create_directories(file.parent_path(), ec);
    if (ec) return false;

    std::ofstream out(file);
    if (!out) return false;

    out << speed << '\n';
    return static_cast<bool>(out);
}

static bool set_theme_animation_speed(
    AppState* app,
    int speed,
    size_t& changed,
    std::string& error) {

    changed = 0;

    auto theme = std::find_if(
        app->themes.begin(), app->themes.end(),
        [&](const Theme& item) {
            return item.id == app->theme;
        });

    if (theme == app->themes.end()) {
        error = "O tema selecionado não foi encontrado.";
        return false;
    }

    fs::path theme_dir(theme->path);
    fs::path cursors_dir = theme_dir / "cursors";

    if (!fs::is_directory(cursors_dir)) {
        error = "A pasta cursors do tema não foi encontrada.";
        return false;
    }

    fs::path backup_dir =
        fs::path(app->home) / ".local/share/coinarea/"
        "cursor-animation-backups" /
        animation_safe_key(theme->id) / "cursors";

    std::error_code ec;
    fs::create_directories(backup_dir, ec);

    if (ec) {
        error = "Não foi possível criar a pasta de backups: " +
                ec.message();
        return false;
    }

    for (const auto& entry : fs::directory_iterator(cursors_dir, ec)) {
        if (ec) {
            error = "Erro ao examinar os cursores: " + ec.message();
            return false;
        }

        if (entry.is_symlink(ec) || !entry.is_regular_file(ec))
            continue;

        fs::path original_file = entry.path();
        fs::path backup_file = backup_dir / original_file.filename();

        // 100% restaura exatamente o arquivo original, se houver backup.
        if (speed == 100) {
            if (fs::exists(backup_file)) {
                fs::copy_file(
                    backup_file, original_file,
                    fs::copy_options::overwrite_existing, ec);

                if (ec) {
                    error = "Falha ao restaurar " +
                        original_file.filename().string() + ": " +
                        ec.message();
                    return false;
                }
                ++changed;
            }
            continue;
        }

        // Sempre trabalhar a partir do original, nunca multiplicar
        // repetidamente o atraso já modificado.
        fs::path read_file =
            fs::exists(backup_file) ? backup_file : original_file;

        XcursorComments* comments = nullptr;
        XcursorImages* images = nullptr;

        if (!XcursorFilenameLoad(
                read_file.c_str(), &comments, &images) || !images) {
            if (comments) XcursorCommentsDestroy(comments);
            if (images) XcursorImagesDestroy(images);
            continue;
        }

        if (images->nimage < 2) {
            if (comments) XcursorCommentsDestroy(comments);
            XcursorImagesDestroy(images);
            continue;
        }

        // Criar backup apenas depois de confirmar que é animação.
        if (!fs::exists(backup_file)) {
            fs::copy_file(original_file, backup_file, ec);
            if (ec) {
                if (comments) XcursorCommentsDestroy(comments);
                XcursorImagesDestroy(images);
                error = "Não foi possível preservar o original de " +
                    original_file.filename().string() + ": " +
                    ec.message();
                return false;
            }
        }

        for (int i = 0; i < images->nimage; ++i) {
            const double original_delay =
                static_cast<double>(images->images[i]->delay);

            double adjusted = original_delay * 100.0 / speed;
            adjusted = std::max(1.0, std::min(60000.0, adjusted));

            images->images[i]->delay =
                static_cast<unsigned int>(std::lround(adjusted));
        }

        fs::path temporary = original_file;
        temporary += ".coinarea-tmp-" +
                     std::to_string(g_get_real_time());

        const bool saved = XcursorFilenameSave(
            temporary.c_str(), comments, images);

        if (comments) XcursorCommentsDestroy(comments);
        XcursorImagesDestroy(images);

        if (!saved) {
            fs::remove(temporary, ec);
            error = "Falha ao gravar a animação de " +
                    original_file.filename().string();
            return false;
        }

        // Preservar permissões e substituir o arquivo atomicamente.
        auto permissions = fs::status(original_file, ec).permissions();
        if (!ec)
            fs::permissions(temporary, permissions, ec);

        ec.clear();
        fs::rename(temporary, original_file, ec);

        if (ec) {
            fs::remove(temporary);
            error = "Falha ao atualizar " +
                    original_file.filename().string() + ": " +
                    ec.message();
            return false;
        }

        ++changed;
    }

    return true;
}

static void animation_speed_label_changed(
    GtkRange* range, gpointer data) {

    auto* app = static_cast<AppState*>(data);
    int speed = static_cast<int>(
        std::lround(gtk_range_get_value(range)));

    std::string label = std::to_string(speed) + "%";

    gtk_label_set_text(
        GTK_LABEL(app->animation_value_label), label.c_str());

    preview_animation_reschedule(app);
}

static void animation_theme_selection_changed(
    GtkComboBox* combo, gpointer data) {

    auto* app = static_cast<AppState*>(data);
    const gchar* id = gtk_combo_box_get_active_id(combo);

    if (!id || !app->animation_scale)
        return;

    int speed = load_animation_speed(app->home, id);
    gtk_range_set_value(
        GTK_RANGE(app->animation_scale), speed);
}

static void apply_all_changes(GtkButton* button, gpointer data) {
    auto* app = static_cast<AppState*>(data);

    int speed = static_cast<int>(std::lround(
        gtk_range_get_value(GTK_RANGE(app->animation_scale))));

    size_t changed = 0;
    std::string error;

    if (!set_theme_animation_speed(
            app, speed, changed, error)) {

        GtkWindow* parent = GTK_WINDOW(
            gtk_widget_get_toplevel(app->combo));

        show_import_message(
            parent, GTK_MESSAGE_ERROR, error);
        return;
    }

    if (!save_animation_speed(app->home, app->theme, speed)) {
        GtkWindow* parent = GTK_WINDOW(
            gtk_widget_get_toplevel(app->combo));

        show_import_message(
            parent, GTK_MESSAGE_ERROR,
            "A velocidade foi ajustada, mas não foi possível "
            "salvar a preferência.");
        return;
    }

    if (app->status) {
        std::string message =
            "Velocidade: " + std::to_string(speed) +
            "%. Cursores animados atualizados: " +
            std::to_string(changed) + ".";

        gtk_label_set_text(
            GTK_LABEL(app->status), message.c_str());
    }

    // O aplicador original continua responsável por aplicar
    // o tema e o tamanho ao ambiente gráfico.
    apply_changes(button, data);
}



static void destroy_window_cleanup(GtkWidget*, gpointer data) {
    auto* app = static_cast<AppState*>(data);
    stop_preview_animations(app);
    gtk_main_quit();
}

static void close_app(GtkButton* button, gpointer) {
    GtkWidget* window =
        gtk_widget_get_toplevel(GTK_WIDGET(button));
    gtk_widget_destroy(window);
}



static void change_theme_by_step(AppState* app, int direction) {
    if (!app || !app->combo)
        return;

    GtkTreeModel* model =
        gtk_combo_box_get_model(GTK_COMBO_BOX(app->combo));

    if (!model)
        return;

    const gint count =
        gtk_tree_model_iter_n_children(model, nullptr);

    if (count <= 1)
        return;

    gint current =
        gtk_combo_box_get_active(GTK_COMBO_BOX(app->combo));

    if (current < 0)
        current = 0;

    const gint next = (current + direction + count) % count;

    if (next != current)
        gtk_combo_box_set_active(
            GTK_COMBO_BOX(app->combo), next);
}

static void previous_theme_clicked(GtkButton*, gpointer data) {
    change_theme_by_step(
        static_cast<AppState*>(data), -1);
}

static void next_theme_clicked(GtkButton*, gpointer data) {
    change_theme_by_step(
        static_cast<AppState*>(data), 1);
}

int main(int argc, char* argv[]) {
    gtk_init(&argc, &argv);

    AppState app{};

    app.home = g_get_home_dir();
    app.theme = current_theme(app.home);
    app.aplicador = app.home + "/.local/bin/aplicar-cursor";

    if (!g_file_test(
            app.aplicador.c_str(), G_FILE_TEST_IS_EXECUTABLE)) {
        g_printerr("Aplicador de cursor não encontrado.\n");
        return 1;
    }

    discover_themes(app);

    // Janela principal.
    GtkWidget* window = gtk_window_new(GTK_WINDOW_TOPLEVEL);

    gtk_window_set_title(
        GTK_WINDOW(window),
        "COIN AREA - Personalizador de Cursor");

    gtk_window_set_default_size(GTK_WINDOW(window), 620, 690);
    gtk_window_set_resizable(GTK_WINDOW(window), TRUE);
    gtk_window_set_position(GTK_WINDOW(window), GTK_WIN_POS_CENTER);
    gtk_container_set_border_width(GTK_CONTAINER(window), 12);

    GtkWidget* root =
        gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);

    gtk_container_add(GTK_CONTAINER(window), root);

    // Cabeçalho.
    GtkWidget* title = gtk_label_new(NULL);

    gtk_label_set_markup(
        GTK_LABEL(title),
        "<span size='large' weight='bold'>"
        "COIN AREA · PERSONALIZADOR DE CURSOR</span>");

    gtk_widget_set_halign(title, GTK_ALIGN_START);
    gtk_box_pack_start(GTK_BOX(root), title, FALSE, FALSE, 2);

    // Seleção do tema.
    GtkWidget* theme_row =
        gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);

    GtkWidget* theme_label = gtk_label_new("Tema");

    gtk_widget_set_halign(theme_label, GTK_ALIGN_START);

    GtkWidget* combo = gtk_combo_box_text_new();
    app.combo = combo;

    for (const auto& theme : app.themes) {
        std::string label = theme.name;

        gtk_combo_box_text_append(
            GTK_COMBO_BOX_TEXT(combo),
            theme.id.c_str(),
            label.c_str());
    }

    if (!gtk_combo_box_set_active_id(
            GTK_COMBO_BOX(combo), app.theme.c_str()) &&
            !app.themes.empty()) {
        gtk_combo_box_set_active(GTK_COMBO_BOX(combo), 0);
    }

    const gchar* active_theme =
        gtk_combo_box_get_active_id(GTK_COMBO_BOX(combo));

    if (active_theme)
        app.theme = active_theme;

    gtk_widget_set_hexpand(combo, TRUE);

    gtk_box_pack_start(
        GTK_BOX(theme_row), theme_label, FALSE, FALSE, 0);

    gtk_box_pack_start(
        GTK_BOX(theme_row), combo, TRUE, TRUE, 0);

    // Navegação rápida entre os temas.
    GtkWidget* theme_navigation =
        gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);

    GtkWidget* previous_theme_button =
        gtk_button_new_with_label("↑");

    GtkWidget* next_theme_button =
        gtk_button_new_with_label("↓");

    gtk_widget_set_size_request(
        previous_theme_button, 32, 22);

    gtk_widget_set_size_request(
        next_theme_button, 32, 22);

    gtk_button_set_relief(
        GTK_BUTTON(previous_theme_button), GTK_RELIEF_NONE);

    gtk_button_set_relief(
        GTK_BUTTON(next_theme_button), GTK_RELIEF_NONE);

    gtk_widget_set_tooltip_text(
        previous_theme_button, "Selecionar tema anterior");

    gtk_widget_set_tooltip_text(
        next_theme_button, "Selecionar próximo tema");

    gtk_widget_set_sensitive(
        previous_theme_button, app.themes.size() > 1);

    gtk_widget_set_sensitive(
        next_theme_button, app.themes.size() > 1);

    gtk_box_pack_start(
        GTK_BOX(theme_navigation),
        previous_theme_button, FALSE, FALSE, 0);

    gtk_box_pack_start(
        GTK_BOX(theme_navigation),
        next_theme_button, FALSE, FALSE, 0);

    gtk_box_pack_start(
        GTK_BOX(theme_row), theme_navigation, FALSE, FALSE, 0);

    gtk_box_pack_start(
        GTK_BOX(root), theme_row, FALSE, FALSE, 0);

    // Ajustes compactos em duas linhas.
    GtkWidget* settings = gtk_grid_new();

    gtk_grid_set_row_spacing(GTK_GRID(settings), 5);
    gtk_grid_set_column_spacing(GTK_GRID(settings), 10);

    GtkWidget* size_title = gtk_label_new("Tamanho");
    GtkWidget* size_value = gtk_label_new("");

    app.value_label = size_value;

    gtk_widget_set_halign(size_title, GTK_ALIGN_START);
    gtk_widget_set_halign(size_value, GTK_ALIGN_END);

    GtkWidget* size_scale = gtk_scale_new_with_range(
        GTK_ORIENTATION_HORIZONTAL, 16, 64, 1);

    app.scale = size_scale;

    gtk_scale_set_digits(GTK_SCALE(size_scale), 0);
    gtk_scale_set_draw_value(GTK_SCALE(size_scale), FALSE);
    gtk_range_set_increments(GTK_RANGE(size_scale), 1, 4);
    gtk_range_set_value(
        GTK_RANGE(size_scale), current_size(app.home));

    gtk_widget_set_hexpand(size_scale, TRUE);

    GtkWidget* animation_title = gtk_label_new("Animação");
    GtkWidget* animation_value = gtk_label_new("");

    app.animation_value_label = animation_value;

    gtk_widget_set_halign(animation_title, GTK_ALIGN_START);
    gtk_widget_set_halign(animation_value, GTK_ALIGN_END);

    GtkWidget* animation_scale = gtk_scale_new_with_range(
        GTK_ORIENTATION_HORIZONTAL, 1, 200, 1);

    app.animation_scale = animation_scale;

    gtk_scale_set_digits(GTK_SCALE(animation_scale), 0);
    gtk_scale_set_draw_value(GTK_SCALE(animation_scale), FALSE);

    gtk_range_set_increments(
        GTK_RANGE(animation_scale), 1, 10);

    int initial_speed =
        load_animation_speed(app.home, app.theme);

    gtk_range_set_value(
        GTK_RANGE(animation_scale), initial_speed);

    gtk_widget_set_hexpand(animation_scale, TRUE);

    gtk_widget_set_tooltip_text(
        animation_scale,
        "1% é muito lento; 100% é a velocidade original; "
        "200% é duas vezes mais rápido.");

    gtk_grid_attach(
        GTK_GRID(settings), size_title, 0, 0, 1, 1);

    gtk_grid_attach(
        GTK_GRID(settings), size_scale, 1, 0, 1, 1);

    gtk_grid_attach(
        GTK_GRID(settings), size_value, 2, 0, 1, 1);

    gtk_grid_attach(
        GTK_GRID(settings), animation_title, 0, 1, 1, 1);

    gtk_grid_attach(
        GTK_GRID(settings), animation_scale, 1, 1, 1, 1);

    gtk_grid_attach(
        GTK_GRID(settings), animation_value, 2, 1, 1, 1);

    gtk_box_pack_start(
        GTK_BOX(root), settings, FALSE, FALSE, 0);

    // Galeria: área visual principal.
    GtkWidget* preview_frame =
        gtk_frame_new("Pré-visualização");

    GtkWidget* preview_scroll =
        gtk_scrolled_window_new(nullptr, nullptr);

    gtk_scrolled_window_set_policy(
        GTK_SCROLLED_WINDOW(preview_scroll),
        GTK_POLICY_NEVER,
        GTK_POLICY_AUTOMATIC);

    gtk_widget_set_size_request(preview_scroll, -1, 240);
    gtk_widget_set_vexpand(preview_scroll, TRUE);

    app.preview_grid = gtk_flow_box_new();

    gtk_flow_box_set_selection_mode(
        GTK_FLOW_BOX(app.preview_grid), GTK_SELECTION_NONE);

    gtk_flow_box_set_homogeneous(
        GTK_FLOW_BOX(app.preview_grid), TRUE);

    gtk_flow_box_set_min_children_per_line(
        GTK_FLOW_BOX(app.preview_grid), 1);

    gtk_flow_box_set_max_children_per_line(
        GTK_FLOW_BOX(app.preview_grid), 16);

    gtk_flow_box_set_row_spacing(
        GTK_FLOW_BOX(app.preview_grid), 5);

    gtk_flow_box_set_column_spacing(
        GTK_FLOW_BOX(app.preview_grid), 5);

    gtk_widget_set_margin_start(app.preview_grid, 5);
    gtk_widget_set_margin_end(app.preview_grid, 5);
    gtk_widget_set_margin_top(app.preview_grid, 5);
    gtk_widget_set_margin_bottom(app.preview_grid, 5);

    gtk_container_add(
        GTK_CONTAINER(preview_scroll), app.preview_grid);

    gtk_container_add(
        GTK_CONTAINER(preview_frame), preview_scroll);

    gtk_box_pack_start(
        GTK_BOX(root), preview_frame, TRUE, TRUE, 0);

    // Informações técnicas recolhidas por padrão.
    GtkWidget* details = gtk_expander_new("Detalhes do tema");

    GtkWidget* detail_box =
        gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);

    app.info_label = gtk_label_new("");
    gtk_label_set_line_wrap(GTK_LABEL(app.info_label), TRUE);
    gtk_label_set_selectable(GTK_LABEL(app.info_label), TRUE);
    gtk_widget_set_halign(app.info_label, GTK_ALIGN_START);

    app.sizes_label = gtk_label_new("");
    gtk_label_set_line_wrap(GTK_LABEL(app.sizes_label), TRUE);
    gtk_widget_set_halign(app.sizes_label, GTK_ALIGN_START);

    gtk_box_pack_start(
        GTK_BOX(detail_box), app.info_label, FALSE, FALSE, 2);

    gtk_box_pack_start(
        GTK_BOX(detail_box), app.sizes_label, FALSE, FALSE, 2);

    gtk_container_add(GTK_CONTAINER(details), detail_box);
    gtk_box_pack_start(GTK_BOX(root), details, FALSE, FALSE, 0);

    // Primeira linha de ações: importação e atualização.
    GtkWidget* import_row =
        gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);

    GtkWidget* refresh_button =
        gtk_button_new_with_label("Atualizar lista");

    GtkWidget* import_button =
        gtk_button_new_with_label("Importar pasta");

    GtkWidget* archive_button =
        gtk_button_new_with_label("Importar arquivo");

    gtk_widget_set_tooltip_text(
        refresh_button, "Atualizar a lista de temas instalados.");

    gtk_widget_set_tooltip_text(
        import_button, "Importar um tema a partir de uma pasta.");

    gtk_widget_set_tooltip_text(
        archive_button, "Importar um tema a partir de ZIP, TAR ou GZ.");

    gtk_box_pack_start(
        GTK_BOX(import_row), refresh_button, TRUE, TRUE, 0);

    gtk_box_pack_start(
        GTK_BOX(import_row), import_button, TRUE, TRUE, 0);

    gtk_box_pack_start(
        GTK_BOX(import_row), archive_button, TRUE, TRUE, 0);

    gtk_box_pack_start(
        GTK_BOX(root), import_row, FALSE, FALSE, 0);

    // Segunda linha: ações principais.
    GtkWidget* action_row =
        gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);

    GtkWidget* apply_button =
        gtk_button_new_with_label("Aplicar alterações");

    GtkWidget* close_button =
        gtk_button_new_with_label("Fechar");

    app.apply_button = apply_button;

    gtk_widget_set_hexpand(apply_button, TRUE);

    gtk_box_pack_start(
        GTK_BOX(action_row), apply_button, TRUE, TRUE, 0);

    gtk_box_pack_start(
        GTK_BOX(action_row), close_button, FALSE, FALSE, 0);

    gtk_box_pack_start(
        GTK_BOX(root), action_row, FALSE, FALSE, 0);

    // Estado discreto.
    app.status = gtk_label_new("Pronto");

    gtk_widget_set_halign(app.status, GTK_ALIGN_START);
    gtk_label_set_ellipsize(
        GTK_LABEL(app.status), PANGO_ELLIPSIZE_END);

    gtk_widget_set_tooltip_text(
        app.status, "Mensagens de operação do aplicativo.");

    gtk_box_pack_start(
        GTK_BOX(root), app.status, FALSE, FALSE, 0);

    // Sinais e atualizações.
    g_signal_connect(
        animation_scale, "value-changed",
        G_CALLBACK(animation_speed_label_changed), &app);

    g_signal_connect(
        combo, "changed",
        G_CALLBACK(animation_theme_selection_changed), &app);

    g_signal_connect(
        combo, "changed",
        G_CALLBACK(on_theme_changed), &app);

    g_signal_connect(
        previous_theme_button, "clicked",
        G_CALLBACK(previous_theme_clicked), &app);

    g_signal_connect(
        next_theme_button, "clicked",
        G_CALLBACK(next_theme_clicked), &app);

    g_signal_connect(
        size_scale, "value-changed",
        G_CALLBACK(on_scale_changed), &app);

    g_signal_connect(
        refresh_button, "clicked",
        G_CALLBACK(refresh_themes), &app);

    g_signal_connect(
        import_button, "clicked",
        G_CALLBACK(import_theme), &app);

    g_signal_connect(
        archive_button, "clicked",
        G_CALLBACK(import_archive), &app);

    g_signal_connect(
        apply_button, "clicked",
        G_CALLBACK(apply_all_changes), &app);

    g_signal_connect(
        close_button, "clicked",
        G_CALLBACK(close_app), nullptr);

    g_signal_connect(
        window, "destroy",
        G_CALLBACK(destroy_window_cleanup), &app);

    // Primeira apresentação.
    update_size_info(&app);
    update_theme_details(&app);
    animation_speed_label_changed(
        GTK_RANGE(animation_scale), &app);
    update_value(&app);

    gtk_widget_show_all(window);
    gtk_main();

    return 0;
}
