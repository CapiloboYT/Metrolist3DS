#include <3ds.h>
#include <curl/curl.h>
#include <dirent.h>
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
    bool dsp_paused;
    char message[128];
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

static bool consume_audio(Job *job, const unsigned char *data, size_t size)
{
    if (size > job->remaining)
        size = job->remaining;
    job->remaining -= size;
    if (job->mode == SAVE)
        return true;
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
    (void)total;
    (void)now;
    (void)upload_total;
    (void)upload_now;
    Job *job = context;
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

static void run_job(void *context)
{
    Job *job = context;
    bool ok = false;
    if (job->mode == SAVE) {
        if (access(DOWNLOAD, F_OK) == 0) {
            snprintf(job->message, sizeof(job->message), "Mueve download.wav antes de guardar otro.");
        } else if ((job->target = fopen(PARTIAL, "wb")) != NULL) {
            ok = fetch(job);
            bool closed = fclose(job->target) == 0;
            ok = ok && closed && job->wav.channels && !job->remaining &&
                 !atomic_load(&job->stop);
            if (ok)
                ok = rename(PARTIAL, DOWNLOAD) == 0;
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
                 job->mode == SAVE ? "Guardado como download.wav." : "Reproduccion terminada.");
    else if (!job->message[0])
        snprintf(job->message, sizeof(job->message), "WAV incompleto o error de entrada/salida.");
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
#define VISIBLE_ROWS 13

static char rows[MAX_ROWS][256];
static unsigned row_count, selected;
static unsigned view;
static const char *const views[] = {"Biblioteca", "Favoritos", "YouTube"};

static int compare_rows(const void *left, const void *right)
{
    return strcasecmp(left, right);
}

static bool safe_name(const char *name)
{
    size_t n = strlen(name);
    if (n <= 4 || n >= sizeof(rows[0]) || strcasecmp(name + n - 4, ".wav"))
        return false;
    for (const unsigned char *p = (const unsigned char *)name; *p; ++p)
        if (*p < 32 || *p == '/' || *p == '\\' || *p == ':')
            return false;
    return true;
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
                if (!safe_name(entry->d_name))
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
        FILE *file = fopen(view == 1 ? FAVORITES : GOOGLE_LIST, "rb");
        if (file) {
            char line[1024];
            while (row_count < MAX_ROWS && fgets(line, sizeof(line), file)) {
                line[strcspn(line, "\r\n")] = '\0';
                if (line[0] && (view == 2 || safe_name(line)))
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

/* Restrict displayed bytes to printable ASCII for libctru's console font. */
static void print_label(const char *label, unsigned width)
{
    for (const unsigned char *p = (const unsigned char *)label; *p && width; ++p) {
        if ((*p & 0xc0) == 0x80)
            continue;
        putchar(*p >= 32 && *p < 127 ? *p : '?');
        --width;
    }
}

static void render(PrintConsole *top, PrintConsole *bottom, const char *status)
{
    consoleSelect(top);
    consoleClear();
    puts("\x1b[36m  METROLIST 3DS\x1b[0m\n  __________________________________________\n");
    printf("  %s\n\n  ", views[view]);
    print_label(status, 46);
    puts("\n");
    if (row_count) {
        printf("  %u / %u\n  ", selected + 1, row_count);
        print_label(rows[selected], 46);
        if (view == 2)
            puts("\n\n  Metadatos importados en el ordenador.");
    }
    consoleSelect(bottom);
    consoleClear();
    printf("\x1b[36m  %s\x1b[0m\n\n", views[view]);
    if (!row_count)
        puts(view == 2 ? "  Sin importar. Usa google_sync.py." : "  Aun no hay pistas.");
    unsigned first = selected / VISIBLE_ROWS * VISIBLE_ROWS;
    for (unsigned i = first; i < row_count && i < first + VISIBLE_ROWS; ++i) {
        printf(i == selected ? "\x1b[32m > " : "   ");
        print_label(rows[i], 35);
        puts("\x1b[0m");
    }
    puts("\n Izq/Der  Vistas    Arriba/Abajo  Lista\n"
         " A  Abrir/Pausa    SELECT  Favorito\n"
         " X  URL    L  Streaming    Y  Guardar\n"
         " R  Descarga    B  Cancelar    START");
}

int main(void)
{
    gfxInitDefault();
    PrintConsole top, bottom;
    consoleInit(GFX_TOP, &top);
    consoleInit(GFX_BOTTOM, &bottom);
    mkdir("sdmc:/3ds", 0777);
    mkdir("sdmc:/3ds/MetroList-3DS", 0777);
    mkdir(LIBRARY, 0777);

    bool audio = R_SUCCEEDED(ndspInit());
    if (audio)
        ndspSetOutputMode(NDSP_OUTPUT_STEREO);
    void *soc_buffer = memalign(4096, 1024 * 1024);
    bool sockets = soc_buffer && R_SUCCEEDED(socInit(soc_buffer, 1024 * 1024));
    bool network = sockets && curl_global_init(CURL_GLOBAL_DEFAULT) == CURLE_OK;
    char url[1024] = "";
    char filename[128] = "track.wav";
    Thread thread = NULL;
    reload_rows();
    render(&top, &bottom, "Selecciona un archivo o una URL.");
    while (aptMainLoop()) {
        hidScanInput();
        u32 keys = hidKeysDown();
        if (keys & KEY_START)
            break;
        if (thread && atomic_load(&job.done)) {
            threadJoin(thread, U64_MAX);
            threadFree(thread);
            thread = NULL;
            reload_rows();
            render(&top, &bottom, job.message);
        }
        if (thread) {
            if (keys & KEY_B)
                atomic_store(&job.stop, true);
            if ((keys & KEY_A) && job.mode != SAVE) {
                bool paused = !atomic_load(&job.pause);
                atomic_store(&job.pause, paused);
                render(&top, &bottom, paused ? "En pausa." : "Reproduciendo...");
            }
        } else if (keys & (KEY_LEFT | KEY_RIGHT)) {
            view = (view + ((keys & KEY_RIGHT) ? 1 : 2)) % 3;
            selected = 0;
            reload_rows();
            render(&top, &bottom, "Selecciona un elemento.");
        } else if (keys & (KEY_UP | KEY_DOWN)) {
            if (row_count) {
                selected = (selected + ((keys & KEY_DOWN) ? 1 : row_count - 1)) % row_count;
                render(&top, &bottom, "Selecciona un elemento.");
            }
        } else if (keys & KEY_SELECT) {
            if (row_count && view != 2) {
                bool ok = toggle_favorite(rows[selected]);
                reload_rows();
                render(&top, &bottom, ok ? "Favoritos actualizados." : "Error al guardar favoritos.");
            }
        } else if (keys & KEY_X) {
            if (prompt(url, sizeof(url), "URL HTTPS directa de un WAV", "Guardar"))
                render(&top, &bottom, "URL configurada.");
        } else if ((keys & KEY_A) && view == 2) {
            render(&top, &bottom, "Lista de metadatos de YouTube.");
        } else if (keys & (KEY_A | KEY_R | KEY_L | KEY_Y)) {
            Mode mode = (keys & KEY_Y) ? SAVE : (keys & KEY_L) ? STREAM : LOCAL;
            if (mode != SAVE && !audio) {
                render(&top, &bottom, "NDSP no disponible.");
            } else if (mode != LOCAL && (!network || strncmp(url, "https://", 8))) {
                render(&top, &bottom, "Necesitas red y una URL HTTPS.");
            } else {
                bool accepted = true;
                memset(&job, 0, sizeof(job));
                atomic_init(&job.stop, false);
                atomic_init(&job.pause, false);
                atomic_init(&job.done, false);
                job.mode = mode;
                if (mode == SAVE) {
                    char confirmation[16] = "";
                    accepted = prompt(confirmation, sizeof(confirmation),
                        "Si puedes descargarlo, escribe SI", "Confirmar") &&
                        !strcmp(confirmation, "SI");
                }
                if (mode != LOCAL) {
                    snprintf(job.input, sizeof(job.input), "%s", url);
                } else if (keys & KEY_R) {
                    snprintf(job.input, sizeof(job.input), "%s", DOWNLOAD);
                } else if (row_count) {
                    snprintf(job.input, sizeof(job.input), "%s%s", LIBRARY, rows[selected]);
                } else {
                    accepted = prompt(filename, sizeof(filename), "Archivo WAV en music/", "Abrir") &&
                        !strpbrk(filename, "/\\:") && strcmp(filename, ".") && strcmp(filename, "..");
                    snprintf(job.input, sizeof(job.input), "%s%s", LIBRARY, filename);
                }
                if (accepted)
                    thread = threadCreate(run_job, &job, 64 * 1024, 0x30, -2, false);
                render(&top, &bottom, thread ? "Procesando..." :
                       accepted ? "No se pudo iniciar la tarea." : "Operacion cancelada.");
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
    gfxExit();
    return 0;
}
