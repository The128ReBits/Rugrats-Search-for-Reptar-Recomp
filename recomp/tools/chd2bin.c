/* chd2bin: unpack a one-track CD CHD (MAME's compressed disc format, as chdman createcd makes it) back into the
   raw .bin it was made from: every sector as its 2352 bytes, no subcode. The launcher runs it when the player picks
   a .chd, then checks the SHA1 of the .bin as it does for any other disc image.

   usage: chd2bin <in.chd> <out.bin>
   Prints "progress <0..1>" lines on stdout while it works and one "error: ..." line on failure (exit 1).
   Exit 3 = the CHD is fine but not a single raw data track (a multi-track or audio disc, or 2048-byte sectors).

   Built by the launcher with the installer's clang against recomp/vendor/libchdr (unity.c):
     clang -O2 -I vendor/libchdr/include -DWANT_RAW_DATA_SECTOR=1 -DWANT_SUBCODE=1 -DVERIFY_BLOCK_CRC=1
           tools/chd2bin.c vendor/libchdr/unity.c -o chd2bin.exe
   Paths are taken as UTF-16 on Windows (wmain) so any file name works. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <libchdr/chd.h>
#include <libchdr/cdrom.h>

#ifdef _WIN32
#include <wchar.h>
#define PATH_T wchar_t
#define OPEN(p, m) _wfopen(p, L##m)
#define MAIN wmain
#define REMOVE _wremove
#else
#define PATH_T char
#define OPEN(p, m) fopen(p, m)
#define MAIN main
#define REMOVE remove
#endif

static int fail(int code, const char *msg, const char *detail) {
    printf("error: %s%s%s\n", msg, detail ? ": " : "", detail ? detail : "");
    fflush(stdout);
    return code;
}

/* track 1 of the CHD: its type, frames stored (pregap included when the CHD holds it) and the frames to skip first */
static int track_info(chd_file *chd, char *type, int *frames, int *skip, int *ntracks) {
    char meta[256];
    uint32_t len = 0;
    int track = 0, pregap = 0, postgap = 0;
    char subtype[32] = "", pgtype[32] = "", pgsub[32] = "";
    *frames = *skip = 0;
    *ntracks = 0;
    for (int i = 0; i < 99; i++) {   /* count the tracks: CHT2 (current chdman), else CHTR (older) */
        if (chd_get_metadata(chd, CDROM_TRACK_METADATA2_TAG, i, meta, sizeof meta - 1, &len, NULL, NULL) != CHDERR_NONE &&
            chd_get_metadata(chd, CDROM_TRACK_METADATA_TAG, i, meta, sizeof meta - 1, &len, NULL, NULL) != CHDERR_NONE)
            break;
        (*ntracks)++;
    }
    if (chd_get_metadata(chd, CDROM_TRACK_METADATA2_TAG, 0, meta, sizeof meta - 1, &len, NULL, NULL) == CHDERR_NONE) {
        meta[len < sizeof meta ? len : sizeof meta - 1] = 0;
        if (sscanf(meta, CDROM_TRACK_METADATA2_FORMAT, &track, type, subtype, frames, &pregap, pgtype, pgsub,
                   &postgap) != 8)
            return 0;
        if (pgtype[0] == 'V')   /* the pregap's frames are stored in front of the track */
            *skip = pregap;
        return 1;
    }
    if (chd_get_metadata(chd, CDROM_TRACK_METADATA_TAG, 0, meta, sizeof meta - 1, &len, NULL, NULL) == CHDERR_NONE) {
        meta[len < sizeof meta ? len : sizeof meta - 1] = 0;
        return sscanf(meta, CDROM_TRACK_METADATA_FORMAT, &track, type, subtype, frames) == 4;
    }
    return 0;
}

int MAIN(int argc, PATH_T **argv) {
    if (argc != 3)
        return fail(2, "usage: chd2bin <in.chd> <out.bin>", NULL);
    FILE *in = OPEN(argv[1], "rb");
    if (!in)
        return fail(1, "can't open the CHD file", NULL);
    chd_file *chd = NULL;
    chd_error err = chd_open_file(in, CHD_OPEN_READ, NULL, &chd);
    if (err != CHDERR_NONE) {
        fclose(in);
        return fail(1, "not a readable CHD file", chd_error_string(err));
    }
    const chd_header *h = chd_get_header(chd);
    char type[32] = "";
    int frames, skip, ntracks;
    if (h->unitbytes != CD_FRAME_SIZE || h->hunkbytes % CD_FRAME_SIZE || !track_info(chd, type, &frames, &skip, &ntracks)) {
        chd_close(chd);
        fclose(in);
        return fail(3, "this CHD is not a CD image", NULL);
    }
    if (ntracks != 1 || (strcmp(type, "MODE2_RAW") && strcmp(type, "MODE1_RAW"))) {
        char d[96];
        snprintf(d, sizeof d, "%d track(s), track 1 is %s", ntracks, type);
        chd_close(chd);
        fclose(in);
        return fail(3, "this CHD is not a single raw data track", d);
    }
    uint32_t per_hunk = h->hunkbytes / CD_FRAME_SIZE;
    uint64_t last = (uint64_t)frames;   /* frames counts the stored pregap too */
    if (frames <= skip || (last + per_hunk - 1) / per_hunk > h->totalhunks) {
        chd_close(chd);
        fclose(in);
        return fail(1, "the CHD's track table doesn't match its size", NULL);
    }
    FILE *out = OPEN(argv[2], "wb");
    if (!out) {
        chd_close(chd);
        fclose(in);
        return fail(1, "can't create the output file", NULL);
    }
    uint8_t *hunk = malloc(h->hunkbytes);
    uint32_t cur = UINT32_MAX;
    int rc = 0;
    for (uint64_t f = skip; f < last; f++) {
        uint32_t hn = (uint32_t)(f / per_hunk);
        if (hn != cur) {
            err = chd_read(chd, hn, hunk);
            if (err != CHDERR_NONE) {
                rc = fail(1, "the CHD is damaged", chd_error_string(err));
                break;
            }
            cur = hn;
            if (hn % 256 == 0) {
                printf("progress %.3f\n", (double)(f - skip) / (double)(last - skip));
                fflush(stdout);
            }
        }
        if (fwrite(hunk + (f % per_hunk) * CD_FRAME_SIZE, 1, CD_MAX_SECTOR_DATA, out) != CD_MAX_SECTOR_DATA) {
            rc = fail(1, "can't write the output file (disk full?)", NULL);
            break;
        }
    }
    free(hunk);
    if (fclose(out) && !rc)
        rc = fail(1, "can't write the output file (disk full?)", NULL);
    chd_close(chd);
    fclose(in);
    if (rc) {
        REMOVE(argv[2]);   /* only our own half-written .bin, never the player's file */
        return rc;
    }
    printf("progress 1.000\n");
    return 0;
}
