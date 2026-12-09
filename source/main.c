#include <3ds.h>
#include <citro2d.h>
#include <curl/curl.h>
#include <dirent.h>
#include <mpg123.h>
#include <malloc.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>
#include "wav.h"

#define LIBRARY "sdmc:/3ds/MetroList-3DS/music/"
#define GOOGLE_LIST "sdmc:/3ds/MetroList-3DS/youtube.txt"
#define MUSIC_LIST "sdmc:/3ds/MetroList-3DS/ytmusic.txt"
#define FAVORITES "sdmc:/3ds/MetroList-3DS/favorites.txt"
#define DOWNLOAD LIBRARY "download.wav"
#define PARTIAL LIBRARY "download.part"
#define CA_FILE "sdmc:/config/ssl/cacert.pem"
#define AUDIO_BLOCK 8192
#define BUFFER_COUNT 3
#define DOWNLOAD_LIMIT (128u * 1024u * 1024u)

typedef enum { LOCAL, STREAM, SAVE } Mode;

typedef struct {
    Mode mode;
    char input[1024];
    atomic_bool stop;
    atomic_bool pause;
    atomic_bool done;
    atomic_uint progress;
    bool dsp_paused;
    bool succeeded;
    char message[128];
    char save_to[512];
    FILE *target;
    size_t written;
    unsigned char header[65536];
    size_t header_size;
    WavInfo wav;
    size_t remaining;
    unsigned slot;
    size_t used;
    ndspWaveBuf buffers[BUFFER_COUNT];
    unsigned char *audio;
} Job;

static Job job;

static bool wait_for_audio(Job *job, bool wait_all)
{
    while (!atomic_load(&job->stop)) {
        bool paused = atomic_load(&job->pause);
        if (paused != job->dsp_paused) {
            ndspChnSetPaused(0, paused);
            job->dsp_paused = paused;
        }
        bool busy = false;
        for (unsigned i = 0; i < BUFFER_COUNT; ++i) {
            unsigned index = wait_all ? i : job->slot;
            int status = job->buffers[index].status;
            busy |= status == NDSP_WBUF_QUEUED || status == NDSP_WBUF_PLAYING;
            if (!wait_all)
                break;
        }
        if (!busy)
            return true;
        svcSleepThread(2000000);
    }
    return false;
}

static void queue_audio(Job *job)
{
    unsigned char *data = job->audio + job->slot * AUDIO_BLOCK;
    ndspWaveBuf *buffer = &job->buffers[job->slot];
    buffer->data_vaddr = data;
    buffer->nsamples = job->used / (2 * job->wav.channels);
    DSP_FlushDataCache(data, job->used);
    ndspChnWaveBufAdd(0, buffer);
    job->slot = (job->slot + 1) % BUFFER_COUNT;
    job->used = 0;
}

static bool push_pcm(Job *job, const unsigned char *data, size_t size)
{
    while (size) {
        if (!wait_for_audio(job, false))
            return false;
        size_t space = AUDIO_BLOCK - job->used;
        size_t count = size < space ? size : space;
        memcpy(job->audio + job->slot * AUDIO_BLOCK + job->used, data, count);
        job->used += count;
        size -= count;
        data += count;
        if (job->used == AUDIO_BLOCK)
            queue_audio(job);
    }
    return true;
}

static bool consume_audio(Job *job, const unsigned char *data, size_t size)
{
    if (size > job->remaining)
        size = job->remaining;
    job->remaining -= size;
    return job->mode == SAVE || push_pcm(job, data, size);
}

static size_t receive(char *bytes, size_t size, size_t count, void *context)
{
    Job *job = context;
    size_t total = size * count;
    if (atomic_load(&job->stop))
        return 0;
    const unsigned char *data = (const unsigned char *)bytes;
    size_t available = total;

    if (!job->wav.channels) {
        size_t room = sizeof(job->header) - job->header_size;
        size_t copied = available < room ? available : room;
        memcpy(job->header + job->header_size, data, copied);
        job->header_size += copied;
        int state = wav_header(job->header, job->header_size, &job->wav);
        if (state < 0 || (!state && job->header_size == sizeof(job->header))) {
            snprintf(job->message, sizeof(job->message), "WAV incompatible.");
            return 0;
        }
        if (state > 0) {
            job->remaining = job->wav.bytes;
            if (job->mode != SAVE) {
                ndspChnSetRate(0, job->wav.rate);
                ndspChnSetFormat(0, job->wav.channels == 1 ?
                    NDSP_FORMAT_MONO_PCM16 : NDSP_FORMAT_STEREO_PCM16);
            }
            if (!consume_audio(job, job->header + job->wav.offset,
                    job->header_size - job->wav.offset))
                return 0;
        }
        data += copied;
        available -= copied;
    }
    if (!consume_audio(job, data, available))
        return 0;
    if (job->target) {
        if (total > DOWNLOAD_LIMIT - job->written ||
            fwrite(bytes, 1, total, job->target) != total) {
            snprintf(job->message, sizeof(job->message), "Limite o error de escritura en SD.");
            return 0;
        }
        job->written += total;
    }
    return total;
}

static int progress(void *context, curl_off_t total, curl_off_t now,
                    curl_off_t upload_total, curl_off_t upload_now)
{
    (void)upload_total;
    (void)upload_now;
    Job *job = context;
    if (total > 0 && now >= 0 && now <= total)
        atomic_store(&job->progress, (unsigned)((double)now * 100 / total));
    return atomic_load(&job->stop) ? 1 : 0;
}

static bool fetch(Job *job)
{
    CURL *curl = curl_easy_init();
    if (!curl)
        return false;
    curl_easy_setopt(curl, CURLOPT_URL, job->input);
    curl_easy_setopt(curl, CURLOPT_PROTOCOLS_STR, "https");
    curl_easy_setopt(curl, CURLOPT_CAINFO, CA_FILE);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 1L);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 2L);
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 0L);
    curl_easy_setopt(curl, CURLOPT_FAILONERROR, 1L);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 10L);
    curl_easy_setopt(curl, CURLOPT_LOW_SPEED_LIMIT, 1L);
    curl_easy_setopt(curl, CURLOPT_LOW_SPEED_TIME, 15L);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, receive);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, job);
    curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, progress);
    curl_easy_setopt(curl, CURLOPT_XFERINFODATA, job);
    CURLcode result = curl_easy_perform(curl);
    long status = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
    if (!job->message[0] && (result != CURLE_OK || status != 200))
        snprintf(job->message, sizeof(job->message), "HTTPS %ld: %s", status,
                 curl_easy_strerror(result));
    curl_easy_cleanup(curl);
    return result == CURLE_OK && status == 200;
}

static bool read_local(Job *job)
{
    FILE *file = fopen(job->input, "rb");
    if (!file) {
        snprintf(job->message, sizeof(job->message), "No se pudo abrir el archivo.");
        return false;
    }
    unsigned char bytes[4096];
    bool ok = true;
    size_t read;
    while ((!job->wav.channels || job->remaining) &&
           (read = fread(bytes, 1, sizeof(bytes), file)) != 0) {
        if (receive((char *)bytes, 1, read, job) != read) {
            ok = false;
            break;
        }
    }
    ok = ok && !ferror(file);
    fclose(file);
    return ok;
}

static bool ends_with(const char *text, const char *suffix)
{
    size_t len = strlen(text), ending = strlen(suffix);
    return len >= ending && !strcasecmp(text + len - ending, suffix);
}

static bool read_mp3(Job *job)
{
    mpg123_handle *decoder = mpg123_new(NULL, NULL);
    if (!decoder)
        return false;
    bool ok = false;
    if (mpg123_open(decoder, job->input) == MPG123_OK) {
        long rate;
        int channels, encoding;
        if (mpg123_getformat(decoder, &rate, &channels, &encoding) == MPG123_OK &&
            encoding == MPG123_ENC_SIGNED_16 && (channels == 1 || channels == 2) &&
            rate >= 8000 && rate <= 48000) {
            job->wav.channels = channels;
            ndspChnSetRate(0, rate);
            ndspChnSetFormat(0, channels == 1 ? NDSP_FORMAT_MONO_PCM16 : NDSP_FORMAT_STEREO_PCM16);
            unsigned char pcm[4096];
            size_t bytes;
            int result;
            do {
                result = mpg123_read(decoder, pcm, sizeof(pcm), &bytes);
                if ((result != MPG123_OK && result != MPG123_DONE) ||
                    !push_pcm(job, pcm, bytes))
                    break;
                ok = result == MPG123_DONE;
            } while (result == MPG123_OK && !atomic_load(&job->stop));
        }
        mpg123_close(decoder);
    }
    mpg123_delete(decoder);
    return ok;
}

static void run_job(void *context)
{
    Job *job = context;
    bool ok = false;
    if (job->mode == SAVE) {
        if (access(job->save_to, F_OK) == 0) {
            snprintf(job->message, sizeof(job->message), "Ya existe un archivo con ese nombre.");
        } else if ((job->target = fopen(PARTIAL, "wb")) != NULL) {
            ok = fetch(job);
            bool closed = fclose(job->target) == 0;
            ok = ok && closed && job->wav.channels && !job->remaining &&
                 !atomic_load(&job->stop);
            if (ok)
                ok = rename(PARTIAL, job->save_to) == 0;
            if (!ok)
                remove(PARTIAL);
        } else {
            snprintf(job->message, sizeof(job->message), "No se pudo escribir en la SD.");
        }
    } else {
        job->audio = linearAlloc(AUDIO_BLOCK * BUFFER_COUNT);
        if (job->audio) {
            ndspChnReset(0);
            ndspChnSetInterp(0, NDSP_INTERP_LINEAR);
            if (job->mode == LOCAL && ends_with(job->input, ".mp3"))
                ok = read_mp3(job);
            else
                ok = job->mode == LOCAL ? read_local(job) : fetch(job);
            ok = ok && job->wav.channels && !job->remaining;
            if (ok && job->used)
                queue_audio(job);
            if (ok)
                ok = wait_for_audio(job, true);
            ndspChnWaveBufClear(0);
            linearFree(job->audio);
        }
    }
    if (atomic_load(&job->stop) && !(job->mode == SAVE && ok))
        snprintf(job->message, sizeof(job->message), "Cancelado.");
    else if (ok)
        snprintf(job->message, sizeof(job->message), "%s",
                 job->mode == SAVE ? "Descarga guardada." : "Reproduccion terminada.");
    else if (!job->message[0])
        snprintf(job->message, sizeof(job->message), "Audio incompleto o formato no compatible.");
    job->succeeded = ok && !atomic_load(&job->stop);
    atomic_store(&job->done, true);
}

static bool prompt(char *text, size_t size, const char *hint, const char *button)
{
    SwkbdState keyboard;
    swkbdInit(&keyboard, SWKBD_TYPE_NORMAL, 2, size - 1);
    swkbdSetHintText(&keyboard, hint);
    swkbdSetButton(&keyboard, SWKBD_BUTTON_RIGHT, button, true);
    swkbdSetInitialText(&keyboard, text);
    char result[1024];
    if (swkbdInputText(&keyboard, result, size) != SWKBD_BUTTON_RIGHT || !result[0])
        return false;
    snprintf(text, size, "%s", result);
    return true;
}

#define MAX_ROWS 256
#define VISIBLE_ROWS 5

static char rows[MAX_ROWS][256];
static unsigned row_count, selected;
static unsigned view;
static char query[96];
static const char *const views[] = {"Biblioteca", "Favoritos", "Mis canciones", "Mis listas"};
#define VIEW_COUNT (sizeof(views) / sizeof(views[0]))

static int compare_rows(const void *left, const void *right)
{
    return strcasecmp(left, right);
}

static bool safe_name(const char *name)
{
    size_t n = strlen(name);
    if (n <= 4 || n >= sizeof(rows[0]) ||
        (!ends_with(name, ".wav") && !ends_with(name, ".mp3")))
        return false;
    for (const unsigned char *p = (const unsigned char *)name; *p; ++p)
        if (*p < 32 || *p == '/' || *p == '\\' || *p == ':')
            return false;
    return true;
}

static bool matches(const char *text)
{
    size_t size = strlen(query);
    if (!size)
        return true;
    for (const char *p = text; *p; ++p)
        if (!strncasecmp(p, query, size))
            return true;
    return false;
}

static void reload_rows(void)
{
    unsigned previous = selected;
    row_count = 0;
    if (view == 0) {
        DIR *dir = opendir(LIBRARY);
        if (dir) {
            struct dirent *entry;
            while (row_count < MAX_ROWS && (entry = readdir(dir))) {
                if (!safe_name(entry->d_name) || !matches(entry->d_name))
                    continue;
                char path[512];
                struct stat st;
                snprintf(path, sizeof(path), "%s%s", LIBRARY, entry->d_name);
                if (!stat(path, &st) && S_ISREG(st.st_mode))
                    memcpy(rows[row_count++], entry->d_name, strlen(entry->d_name) + 1);
            }
            closedir(dir);
            qsort(rows, row_count, sizeof(rows[0]), compare_rows);
        }
    } else {
        const char *path = view == 1 ? FAVORITES : view == 2 ? MUSIC_LIST : GOOGLE_LIST;
        FILE *file = fopen(path, "rb");
        if (file) {
            char line[1024];
            while (row_count < MAX_ROWS && fgets(line, sizeof(line), file)) {
                line[strcspn(line, "\r\n")] = '\0';
                if (line[0] && (view >= 2 || safe_name(line)) && matches(line))
                    snprintf(rows[row_count++], sizeof(rows[0]), "%.255s", line);
            }
            fclose(file);
        }
    }
    selected = row_count && previous >= row_count ? row_count - 1 : previous;
    if (!row_count)
        selected = 0;
}

static bool toggle_favorite(const char *name)
{
    FILE *source = fopen(FAVORITES, "rb");
    FILE *target = fopen(FAVORITES ".tmp", "wb");
    if (!target) {
        if (source)
            fclose(source);
        return false;
    }
    bool found = false, ok = true;
    char line[1024];
    if (source) {
        while (fgets(line, sizeof(line), source)) {
            line[strcspn(line, "\r\n")] = '\0';
            if (!safe_name(line))
                continue;
            if (!strcmp(line, name))
                found = true;
            else if (fprintf(target, "%s\n", line) < 0)
                ok = false;
        }
        ok = ok && !ferror(source);
        fclose(source);
    }
    if (!found && fprintf(target, "%s\n", name) < 0)
        ok = false;
    if (fclose(target))
        ok = false;
    if (ok && rename(FAVORITES ".tmp", FAVORITES) == 0)
        return true;
    remove(FAVORITES ".tmp");
    return false;
}

static C3D_RenderTarget *top, *bottom;
static C2D_TextBuf text_buffer, measure_buffer;
static u32 ink, muted, accent, panel;
static char current_track[256];
static bool queue_enabled;

static void draw_label(const char *label, float x, float y, float scale, float max, u32 color)
{
    char copy[256];
    snprintf(copy, sizeof(copy), "%.255s", label);
    copy[strcspn(copy, "\r\n\t")] = '\0';
    C2D_Text item;
    C2D_TextBufClear(measure_buffer);
    C2D_TextParse(&item, measure_buffer, copy);
    while (item.width * scale > max && copy[0]) {
        size_t end = strlen(copy) - 1;
        while (end && (((unsigned char)copy[end] & 0xc0) == 0x80))
            --end;
        copy[end] = '\0';
        C2D_TextBufClear(measure_buffer);
        C2D_TextParse(&item, measure_buffer, copy);
    }
    C2D_TextParse(&item, text_buffer, copy);
    C2D_TextOptimize(&item);
    C2D_DrawText(&item, C2D_WithColor, x, y, 0.5f, scale, scale, color);
}

static void rect(float x, float y, float width, float height, u32 color)
{
    C2D_DrawRectSolid(x, y, 0.1f, width, height, color);
}

static void render(const char *status)
{
    u32 background = C2D_Color32(18, 15, 24, 255);
    C2D_TextBufClear(text_buffer);
    C3D_FrameBegin(C3D_FRAME_SYNCDRAW);
    C2D_TargetClear(top, background);
    C2D_SceneBegin(top);
    draw_label("MetroList 3DS", 16, 12, .72f, 260, accent);
    rect(16, 48, 132, 132, panel);
    C2D_DrawCircleSolid(82, 114, .2f, 46, C2D_Color32(65, 45, 93, 255));
    C2D_DrawCircleSolid(82, 114, .3f, 27, C2D_Color32(94, 65, 134, 255));
    C2D_DrawCircleSolid(82, 114, .4f, 9, accent);
    const char *label = current_track[0] ? current_track :
                        row_count ? rows[selected] : "Selecciona una pista";
    draw_label(label, 164, 64, .79f, 222, ink);
    if (!current_track[0] && view == 2 && row_count) {
        const char *artist = strchr(label, '\t');
        const char *album = artist ? strchr(artist + 1, '\t') : NULL;
        if (artist)
            draw_label(artist + 1, 164, 92, .57f, 222, muted);
        if (album)
            draw_label(album + 1, 164, 114, .54f, 222, muted);
    }
    draw_label(status, 164, 148, .56f, 222, muted);
    draw_label(queue_enabled ? "Cola: activada" : "Cola: desactivada", 16, 200, .55f, 200, muted);
    if (job.mode == SAVE) {
        rect(164, 174, 218, 5, panel);
        unsigned progress = atomic_load(&job.progress);
        if (progress)
            rect(164, 174, 218 * progress / 100.0f, 5, accent);
    }

    C2D_TargetClear(bottom, background);
    C2D_SceneBegin(bottom);
    for (unsigned i = 0; i < VIEW_COUNT; ++i) {
        rect(i * 80 + 2, 5, 76, 25, i == view ? accent : panel);
        draw_label(views[i], i * 80 + 7, 11, .43f, 68, i == view ? background : ink);
    }
    rect(8, 37, 304, 23, panel);
    draw_label(query[0] ? query : "Buscar por título, artista o álbum", 16, 41, .5f, 287, muted);
    unsigned first = selected / VISIBLE_ROWS * VISIBLE_ROWS;
    if (!row_count)
        draw_label(query[0] ? "Sin resultados" : view >= 2 ? "Biblioteca sin importar" : "Sin pistas",
                   16, 78, .62f, 288, muted);
    for (unsigned i = first; i < row_count && i < first + VISIBLE_ROWS; ++i) {
        float y = 66 + (i - first) * 25;
        rect(8, y, 304, 23, i == selected ? C2D_Color32(63, 46, 86, 255) : panel);
        draw_label(rows[i], 17, y + 4, .55f, 282, i == selected ? accent : ink);
    }
    const char *buttons[] = {"Anterior", "Play / Pausa", "Siguiente", "Red"};
    for (unsigned i = 0; i < 4; ++i) {
        rect(4 + i * 79, 200, 75, 33, i == 1 ? accent : panel);
        draw_label(buttons[i], 11 + i * 79, 210, .48f, 64, i == 1 ? background : ink);
    }
    C3D_FrameEnd(0);
}

int main(void)
{
    gfxInitDefault();
    if (!C3D_Init(C3D_DEFAULT_CMDBUF_SIZE)) {
        gfxExit();
        return 1;
    }
    if (!C2D_Init(C2D_DEFAULT_MAX_OBJECTS)) {
        C3D_Fini();
        gfxExit();
        return 1;
    }
    C2D_Prepare();
    top = C2D_CreateScreenTarget(GFX_TOP, GFX_LEFT);
    bottom = C2D_CreateScreenTarget(GFX_BOTTOM, GFX_LEFT);
    text_buffer = C2D_TextBufNew(2048);
    measure_buffer = C2D_TextBufNew(300);
    if (!top || !bottom || !text_buffer || !measure_buffer) {
        if (text_buffer)
            C2D_TextBufDelete(text_buffer);
        if (measure_buffer)
            C2D_TextBufDelete(measure_buffer);
        C2D_Fini();
        C3D_Fini();
        gfxExit();
        return 1;
    }
    ink = C2D_Color32(245, 239, 251, 255);
    muted = C2D_Color32(191, 176, 204, 255);
    accent = C2D_Color32(211, 171, 255, 255);
    panel = C2D_Color32(41, 32, 54, 255);
    mkdir("sdmc:/3ds", 0777);
    mkdir("sdmc:/3ds/MetroList-3DS", 0777);
    mkdir(LIBRARY, 0777);

    bool audio = R_SUCCEEDED(ndspInit());
    bool mp3 = mpg123_init() == MPG123_OK;
    if (audio)
        ndspSetOutputMode(NDSP_OUTPUT_STEREO);
    void *soc_buffer = memalign(4096, 1024 * 1024);
    bool sockets = soc_buffer && R_SUCCEEDED(socInit(soc_buffer, 1024 * 1024));
    bool network = sockets && curl_global_init(CURL_GLOBAL_DEFAULT) == CURLE_OK;
    char url[1024] = "";
    char filename[256] = "download.wav";
    Thread thread = NULL;
    int direction = 0;
    bool from_list = false;
    unsigned last_progress = 0;
    reload_rows();
    render("Selecciona una pista");
    while (aptMainLoop()) {
        hidScanInput();
        u32 keys = hidKeysDown();
        if (keys & KEY_TOUCH) {
            touchPosition touch;
            hidTouchRead(&touch);
            if (!thread && touch.py < 32) {
                view = touch.px / 80;
                query[0] = '\0';
                selected = 0;
                reload_rows();
                render("Selecciona una pista");
            } else if (!thread && touch.py >= 37 && touch.py < 61) {
                keys |= KEY_Y;
            } else if (!thread && touch.py >= 66 && touch.py < 191) {
                unsigned index = selected / VISIBLE_ROWS * VISIBLE_ROWS + (touch.py - 66) / 25;
                if (index < row_count) {
                    if (index == selected)
                        keys |= KEY_A;
                    selected = index;
                    render("Selecciona una pista");
                }
            } else if (touch.py >= 200) {
                keys |= touch.px < 80 ? KEY_L : touch.px < 160 ? KEY_A :
                        touch.px < 240 ? KEY_R : KEY_START;
            }
        }
        if (thread && atomic_load(&job.done)) {
            threadJoin(thread, U64_MAX);
            threadFree(thread);
            thread = NULL;
            if (!direction && job.succeeded && from_list && queue_enabled && selected + 1 < row_count)
                direction = 1;
            current_track[0] = '\0';
            reload_rows();
            render(job.message);
        }
        if (thread) {
            if (from_list && (keys & (KEY_L | KEY_R))) {
                direction = keys & KEY_R ? 1 : -1;
                atomic_store(&job.stop, true);
            }
            if (keys & KEY_B) {
                direction = 0;
                atomic_store(&job.stop, true);
            }
            if ((keys & KEY_A) && job.mode != SAVE) {
                bool paused = !atomic_load(&job.pause);
                atomic_store(&job.pause, paused);
                render(paused ? "En pausa" : "Reproduciendo");
            }
            if (job.mode == SAVE) {
                unsigned progress = atomic_load(&job.progress);
                if (progress != last_progress) {
                    last_progress = progress;
                    render("Descargando a la SD");
                }
            }
            gspWaitForVBlank();
            continue;
        }

        if (direction) {
            int next = (int)selected + direction;
            direction = 0;
            if (next >= 0 && next < (int)row_count) {
                selected = (unsigned)next;
                keys = KEY_A;
            }
        }
        if (keys & KEY_START) {
            char option[8] = "";
            if (prompt(option, sizeof(option), "1 URL / 2 escuchar / 3 guardar / 4 salir", "Elegir")) {
                if (!strcmp(option, "1")) {
                    if (prompt(url, sizeof(url), "URL HTTPS directa de un WAV", "Guardar"))
                        render("Fuente HTTPS configurada");
                } else if (!strcmp(option, "2")) {
                    keys |= KEY_ZR;
                } else if (!strcmp(option, "3")) {
                    keys |= KEY_ZL;
                } else if (!strcmp(option, "4")) {
                    break;
                }
            }
        }
        if (keys & (KEY_LEFT | KEY_RIGHT)) {
            view = (view + ((keys & KEY_RIGHT) ? 1 : VIEW_COUNT - 1)) % VIEW_COUNT;
            query[0] = '\0';
            selected = 0;
            reload_rows();
            render("Selecciona una pista");
        } else if (keys & (KEY_UP | KEY_DOWN)) {
            if (row_count) {
                selected = (selected + ((keys & KEY_DOWN) ? 1 : row_count - 1)) % row_count;
                render("Selecciona una pista");
            }
        } else if (keys & KEY_Y) {
            if (prompt(query, sizeof(query), "Buscar por titulo, artista o album", "Buscar")) {
                selected = 0;
                reload_rows();
                render("Resultados");
            }
        } else if (keys & KEY_B) {
            query[0] = '\0';
            selected = 0;
            reload_rows();
            render("Selecciona una pista");
        } else if (keys & KEY_X) {
            if (row_count && view < 2) {
                bool ok = toggle_favorite(rows[selected]);
                reload_rows();
                render(ok ? "Favoritos actualizados" : "Error al guardar favoritos");
            }
        } else if (keys & KEY_SELECT) {
            queue_enabled = !queue_enabled;
            render(queue_enabled ? "Cola activada" : "Cola desactivada");
        } else if (!thread && (keys & (KEY_A | KEY_R | KEY_L | KEY_ZL | KEY_ZR))) {
            Mode mode = (keys & KEY_ZL) ? SAVE : (keys & KEY_ZR) ? STREAM : LOCAL;
            if (mode == LOCAL && (keys & (KEY_L | KEY_R)) && row_count)
                selected = (selected + ((keys & KEY_R) ? 1 : row_count - 1)) % row_count;
            if (mode != SAVE && !audio) {
                render("NDSP no disponible");
            } else if (mode != LOCAL && (!network || strncmp(url, "https://", 8))) {
                render("Configura HTTPS en Red");
            } else if (mode == LOCAL && (view >= 2 || !row_count)) {
                render(view >= 2 ? "Catálogo de metadatos" : "Sin pistas en la SD");
            } else if (mode == LOCAL && !mp3 && ends_with(rows[selected], ".mp3")) {
                render("Decodificador MP3 no disponible");
            } else {
                bool accepted = true;
                memset(&job, 0, sizeof(job));
                atomic_init(&job.stop, false);
                atomic_init(&job.pause, false);
                atomic_init(&job.done, false);
                atomic_init(&job.progress, 0);
                job.mode = mode;
                last_progress = 0;
                if (mode == SAVE) {
                    char confirmation[16] = "";
                    accepted = prompt(confirmation, sizeof(confirmation),
                        "Si puedes descargarlo, escribe SI", "Confirmar") &&
                        !strcmp(confirmation, "SI") &&
                        prompt(filename, sizeof(filename), "Nombre del archivo .wav", "Guardar") &&
                        safe_name(filename) && ends_with(filename, ".wav");
                    snprintf(job.save_to, sizeof(job.save_to), "%s%s", LIBRARY, filename);
                }
                if (mode != LOCAL) {
                    snprintf(job.input, sizeof(job.input), "%s", url);
                } else {
                    snprintf(job.input, sizeof(job.input), "%s%s", LIBRARY, rows[selected]);
                }
                if (accepted)
                    thread = threadCreate(run_job, &job, 64 * 1024, 0x30, -2, false);
                from_list = thread && mode == LOCAL;
                snprintf(current_track, sizeof(current_track), "%s",
                         !thread ? "" : from_list ? rows[selected] :
                         mode == SAVE ? filename : "Audio HTTPS");
                render(thread ? (mode == SAVE ? "Descargando a la SD" : "Reproduciendo") :
                       accepted ? "No se pudo iniciar la tarea" : "Operación cancelada");
            }
        }
        gspWaitForVBlank();
    }
    if (thread) {
        atomic_store(&job.stop, true);
        threadJoin(thread, U64_MAX);
        threadFree(thread);
    }
    if (network)
        curl_global_cleanup();
    if (sockets)
        socExit();
    free(soc_buffer);
    if (audio)
        ndspExit();
    if (mp3)
        mpg123_exit();
    C2D_TextBufDelete(measure_buffer);
    C2D_TextBufDelete(text_buffer);
    C2D_Fini();
    C3D_Fini();
    gfxExit();
    return 0;
}
