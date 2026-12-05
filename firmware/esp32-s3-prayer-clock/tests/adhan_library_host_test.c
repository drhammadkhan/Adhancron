#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "adhan_library.h"

static char root[256];
static char library_dir[300];
static char builtin_path[300];
static char config_path[300];

static void write_file(const char *path) {
    FILE *file = fopen(path, "wb");
    assert(file != NULL);
    fputs("ID3 test", file);
    fclose(file);
}

static void add_card_file(const char *name) {
    char path[400];
    snprintf(path, sizeof(path), "%s/%s", library_dir, name);
    write_file(path);
}

static void init(void) {
    const adhan_library_paths_t paths = {
        .library_dir = library_dir,
        .builtin_path = builtin_path,
        .config_path = config_path,
    };
    adhan_library_init(&paths);
}

int main(void) {
    char template[] = "/tmp/adhan-library-XXXXXX";
    assert(mkdtemp(template) != NULL);
    strcpy(root, template);
    snprintf(library_dir, sizeof(library_dir), "%s/adhans", root);
    snprintf(builtin_path, sizeof(builtin_path), "%s/adhan.mp3", root);
    snprintf(config_path, sizeof(config_path), "%s/adhanlib.cfg", root);
    mkdir(library_dir, 0700);
    write_file(builtin_path);
    init();

    /* Names: plain .mp3 file names only. */
    char name[ADHAN_LIBRARY_NAME_MAX];
    assert(adhan_library_valid_name("Makkah Fajr.mp3"));
    assert(!adhan_library_valid_name("../x.mp3"));
    assert(!adhan_library_valid_name(".hidden.mp3"));
    assert(!adhan_library_valid_name("adhan.wav"));
    assert(adhan_library_sanitize_name("C:\\Music\\Makkah: Fajr!.MP3", name, sizeof(name)));
    assert(strcmp(name, "Makkah- Fajr.mp3") == 0);
    assert(adhan_library_sanitize_name("../../evil", name, sizeof(name)));
    assert(strcmp(name, "evil.mp3") == 0);
    assert(!adhan_library_sanitize_name("///", name, sizeof(name)));

    /* Defaults keep the previous single-adhan behaviour. */
    for (int prayer = 0; prayer < 5; prayer++) {
        assert(adhan_library_choose(prayer, 7, name, sizeof(name)));
        assert(strcmp(name, ADHAN_LIBRARY_BUILTIN) == 0);
    }

    add_card_file("Fajr.mp3");
    add_card_file("Madinah.mp3");
    add_card_file("Makkah.mp3");
    add_card_file("notes.txt");
    adhan_library_entry_t entries[ADHAN_LIBRARY_MAX_FILES + 1];
    const int count = adhan_library_list(entries, ADHAN_LIBRARY_MAX_FILES + 1);
    assert(count == 4);
    assert(entries[0].builtin && strcmp(entries[1].name, "Fajr.mp3") == 0);
    assert(strcmp(entries[3].name, "Makkah.mp3") == 0);

    assert(!adhan_library_set_selection("missing.mp3", NULL));
    assert(adhan_library_set_selection("Fajr.mp3", ADHAN_LIBRARY_RANDOM));
    assert(adhan_library_set_rotation(ADHAN_LIBRARY_BUILTIN, false));

    /* Fajr is fixed; the others rotate without the Fajr recording or
     * the excluded built-in, and never repeat back to back. */
    assert(adhan_library_choose(0, 3, name, sizeof(name)) && strcmp(name, "Fajr.mp3") == 0);
    char previous[ADHAN_LIBRARY_NAME_MAX] = "";
    for (unsigned value = 0; value < 20; value++) {
        assert(adhan_library_choose(1 + value % 4, value * 7919u, name, sizeof(name)));
        assert(strcmp(name, "Madinah.mp3") == 0 || strcmp(name, "Makkah.mp3") == 0);
        assert(strcmp(name, previous) != 0);
        strcpy(previous, name);
    }

    /* A recording named for Fajr never joins the random choice, even when
     * ticked and not chosen for Fajr. */
    add_card_file("Makkah Fajr.mp3");
    assert(adhan_library_set_rotation("Makkah Fajr.mp3", true));
    assert(adhan_library_is_fajr_recording("Makkah Fajr.mp3"));
    assert(adhan_library_is_fajr_recording("Fajr.mp3"));
    assert(!adhan_library_is_fajr_recording("Madinah.mp3"));
    for (unsigned value = 0; value < 40; value++) {
        assert(adhan_library_choose(3, value * 2654435761u, name, sizeof(name)));
        assert(strstr(name, "Fajr") == NULL);
    }
    char fajr_card_path[400];
    snprintf(fajr_card_path, sizeof(fajr_card_path), "%s/Makkah Fajr.mp3", library_dir);
    remove(fajr_card_path);

    /* The selection survives a restart. */
    init();
    char fajr[ADHAN_LIBRARY_NAME_MAX];
    char others[ADHAN_LIBRARY_NAME_MAX];
    adhan_library_get_selection(fajr, others);
    assert(strcmp(fajr, "Fajr.mp3") == 0 && strcmp(others, ADHAN_LIBRARY_RANDOM) == 0);
    assert(!adhan_library_in_rotation(ADHAN_LIBRARY_BUILTIN));

    /* The prepared recording is what playback and /audio/adhan.mp3 use,
     * and cannot be deleted while it is current. */
    char path[ADHAN_LIBRARY_PATH_MAX];
    assert(adhan_library_prepare_for_prayer(0, 1));
    adhan_library_current_path(path, sizeof(path));
    assert(strstr(path, "/adhans/Fajr.mp3") != NULL);
    assert(!adhan_library_delete("Fajr.mp3"));
    assert(adhan_library_prepare(ADHAN_LIBRARY_BUILTIN));
    assert(adhan_library_delete("Fajr.mp3"));
    assert(!adhan_library_delete(ADHAN_LIBRARY_BUILTIN));
    adhan_library_get_selection(fajr, others);
    assert(strcmp(fajr, ADHAN_LIBRARY_BUILTIN) == 0);

    /* With the card removed, everything falls back to the built-in file. */
    assert(adhan_library_prepare("Makkah.mp3"));
    char card_path[400];
    snprintf(card_path, sizeof(card_path), "%s/Makkah.mp3", library_dir);
    remove(card_path);
    adhan_library_current_path(path, sizeof(path));
    assert(strcmp(path, builtin_path) == 0);
    snprintf(card_path, sizeof(card_path), "%s/Madinah.mp3", library_dir);
    remove(card_path);
    assert(adhan_library_choose(2, 5, name, sizeof(name)));
    assert(strcmp(name, ADHAN_LIBRARY_BUILTIN) == 0);

    /* Only Fajr recordings ticked and the built-in unticked: the random
     * choice falls back to the built-in adhan, never a Fajr recording. */
    add_card_file("Second Fajr.mp3");
    assert(adhan_library_set_rotation("Second Fajr.mp3", true));
    assert(adhan_library_set_selection("Second Fajr.mp3", ADHAN_LIBRARY_RANDOM));
    for (unsigned value = 0; value < 10; value++) {
        assert(adhan_library_choose(4, value, name, sizeof(name)));
        assert(strcmp(name, ADHAN_LIBRARY_BUILTIN) == 0);
    }

    /* The Fajr adhan synced from GitHub: first install makes it the Fajr
     * choice and keeps it out of rotation; it cannot be deleted; an
     * update does not override a later owner choice. */
    add_card_file(ADHAN_LIBRARY_SYNCED_FAJR);
    adhan_library_synced_fajr_installed(true);
    adhan_library_get_selection(fajr, others);
    assert(strcmp(fajr, ADHAN_LIBRARY_SYNCED_FAJR) == 0);
    assert(!adhan_library_in_rotation(ADHAN_LIBRARY_SYNCED_FAJR));
    assert(!adhan_library_delete(ADHAN_LIBRARY_SYNCED_FAJR));
    const int synced_count = adhan_library_list(entries, ADHAN_LIBRARY_MAX_FILES + 1);
    bool marked = false;
    for (int index = 0; index < synced_count; index++) {
        if (strcmp(entries[index].name, ADHAN_LIBRARY_SYNCED_FAJR) == 0) marked = entries[index].synced;
    }
    assert(marked);
    assert(adhan_library_set_selection(ADHAN_LIBRARY_BUILTIN, NULL));
    adhan_library_synced_fajr_installed(false);
    adhan_library_get_selection(fajr, others);
    assert(strcmp(fajr, ADHAN_LIBRARY_BUILTIN) == 0);

    /* A wiped clock (no saved choices) whose card already holds the synced
     * file adopts it as the Fajr adhan on the next check. */
    remove(config_path);
    init();
    adhan_library_synced_fajr_installed(false);
    adhan_library_get_selection(fajr, others);
    assert(strcmp(fajr, ADHAN_LIBRARY_SYNCED_FAJR) == 0);
    assert(!adhan_library_in_rotation(ADHAN_LIBRARY_SYNCED_FAJR));
    /* ...and an owner's later choice still sticks across restarts. */
    assert(adhan_library_set_selection(ADHAN_LIBRARY_BUILTIN, NULL));
    init();
    adhan_library_synced_fajr_installed(false);
    adhan_library_get_selection(fajr, others);
    assert(strcmp(fajr, ADHAN_LIBRARY_BUILTIN) == 0);

    char command[400];
    snprintf(command, sizeof(command), "rm -rf %s", root);
    assert(system(command) == 0);
    puts("adhan library host test passed");
    return 0;
}
